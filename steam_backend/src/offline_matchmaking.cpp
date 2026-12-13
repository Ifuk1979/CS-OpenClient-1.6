// offline_matchmaking.cpp — реальный (не заглушка) ISteamMatchmakingServers002
// для автономного режима.
//
// Steam-мастер-серверы для GoldSrc больше не отвечают (hl1master.steampowered.com
// не резолвится), поэтому:
//   * Internet — запрос к живым общественным мастерам (ms.cs16.net,
//     ms.tsarvar.com, ms.tvar.me, UDP 27010) по Master Server Query Protocol
//     с фильтром \gamedir\cstrike, затем A2S_INFO-опрос каждого адреса.
//     Если мастера недоступны — откат на широковещательный LAN-запрос.
//   * LAN — широковещательный запрос A2S_INFO на UDP 27015:
//         FF FF FF FF 'T' "Source Engine Query\0"
//     (тот же запрос, что шлёт настоящий steam_api.dll; ReHLDS отвечает на
//      него через SteamGameServer::HandleIncomingPacket форматом 'm').
//     Ответ разбирается как GoldSrc 'm' (legacy, SVC_Info detailed) либо
//     Source 'I'. Старый формат "\key\value" (infostring) Steam-браузером
//     не используется — только для совместимости с древними серверами.
//   * PingServer / PlayerDetails / ServerRules — запросы 'T' / 'U' / 'V'
//     с challenge-протоколом ('A' challenge), как у Valve.
//
// Колбэки нельзя дёргать из рабочего потока: ServerBrowser.dll не
// потокобезопасен. Поток только собирает данные, а Offline_MatchmakingPump()
// из sb::RunFrame() рассылает события в главном потоке, как это делает Valve.
#include "offline_matchmaking.h"

#include "backend_internal.h"

#include "../../external/steamworks/steamtypes.h"
#include "../../external/steamworks/steamclientpublic.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>

#pragma comment( lib, "winhttp.lib" )

#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <new>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// Раскладка Valve (matchmakingtypes.h). Менять нельзя: ServerBrowser.dll
// читает эти поля напрямую.
// ---------------------------------------------------------------------------
struct SNetAdr
{
    uint16 m_usConnectionPort;
    uint16 m_usQueryPort;
    uint32 m_unIP;
};

struct GServerItem
{
    SNetAdr m_NetAdr;
    int m_nPing;
    bool m_bHadSuccessfulResponse;
    bool m_bDoNotRefresh;
    char m_szGameDir[32];
    char m_szMap[32];
    char m_szGameDescription[64];
    uint32 m_nAppID;
    int m_nPlayers;
    int m_nMaxPlayers;
    int m_nBotPlayers;
    bool m_bPassword;
    bool m_bSecure;
    uint32 m_ulTimeLastPlayed;
    int m_nServerVersion;
    char m_szServerName[64];
    char m_szGameTags[128];
    CSteamID m_steamID;
    char m_szRequestedAddress[96];
};

struct IServerListResponse
{
    virtual void ServerResponded( void* hRequest, int iServer ) = 0;
    virtual void ServerFailedToRespond( void* hRequest, int iServer ) = 0;
    virtual void RefreshComplete( void* hRequest, int response ) = 0;
};

struct IPingResponse
{
    virtual void ServerResponded( GServerItem& server ) = 0;
    virtual void ServerFailedToRespond() = 0;
};

struct IPlayersResponse
{
    virtual void AddPlayerToList( const char* pchName, int nScore, float flTimePlayed ) = 0;
    virtual void PlayersFailedToRespond() = 0;
    virtual void PlayersRefreshComplete() = 0;
};

struct IRulesResponse
{
    virtual void RulesResponded( const char* pchRule, const char* pchValue ) = 0;
    virtual void RulesFailedToRespond() = 0;
    virtual void RulesRefreshComplete() = 0;
};

struct PlayerEntry
{
    std::string name;
    int score;
    float time;
};

struct RuleEntry
{
    std::string key;
    std::string value;
};

struct Request
{
    Request()
    {
        InitializeCriticalSection( &lock );
    }

    ~Request()
    {
        DeleteCriticalSection( &lock );
    }

    std::deque<GServerItem> servers;
    std::unordered_set<uint64> serverKeys;
    struct SavedEndpoint { std::string address; uint16 queryPort; };
    std::vector<SavedEndpoint> endpoints;
    IServerListResponse* response = nullptr;
    volatile LONG refreshing = 0;
    volatile LONG cancelled = 0;
    volatile LONG published = 0;
    int dispatched = 0;                 // rows already delivered this refresh
    volatile LONG restartRequested = 0;
    HANDLE thread = nullptr;
    bool lanOnly = false;
    CRITICAL_SECTION lock;
};

struct ServerQuery
{
    enum Kind
    {
        kPing,
        kPlayers,
        kRules,
    };
    Kind kind;
    uint32 ip;      // host order: 127.0.0.1 == 0x7F000001
    uint16 port;    // host order
    void* response;
    int id;         // HServerQuery
    volatile LONG done;
    volatile LONG cancelled;
    volatile LONG published;
    HANDLE thread;
    // results (filled by worker, read by pump)
    bool ok;
    GServerItem item;
    std::vector<PlayerEntry> players;
    std::vector<RuleEntry> rules;
};

using RequestPtr = std::shared_ptr<Request>;
using ServerQueryPtr = std::shared_ptr<ServerQuery>;

std::vector<RequestPtr> g_requests;
std::vector<RequestPtr> g_retiredRequests;
std::vector<ServerQueryPtr> g_serverQueries;
std::vector<ServerQueryPtr> g_retiredServerQueries;
int g_nextQueryId = 1;
bool g_matchmakingActive = false;

struct RequestThreadJob
{
    RequestPtr request;
};

struct ServerQueryThreadJob
{
    ServerQueryPtr query;
};

void CopyStr( char* dst, size_t dstSize, const std::string& value )
{
    if ( !dstSize )
        return;
    strncpy_s( dst, dstSize, value.c_str(), _TRUNCATE );
}

// ---------------------------------------------------------------------------
// Бинарный ридер ответов GoldSrc / Source.
// ---------------------------------------------------------------------------
struct Reader
{
    const unsigned char* data;
    int size;
    int pos;

    bool Byte( unsigned char* out )
    {
        if ( pos + 1 > size )
            return false;
        *out = data[pos++];
        return true;
    }

    bool U16( uint16* out )
    {
        if ( pos + 2 > size )
            return false;
        *out = static_cast<uint16>( data[pos] | ( data[pos + 1] << 8 ) );
        pos += 2;
        return true;
    }

    bool U32( uint32* out )
    {
        if ( pos + 4 > size )
            return false;
        *out = static_cast<uint32>( data[pos] ) | ( static_cast<uint32>( data[pos + 1] ) << 8 )
             | ( static_cast<uint32>( data[pos + 2] ) << 16 ) | ( static_cast<uint32>( data[pos + 3] ) << 24 );
        pos += 4;
        return true;
    }

    bool I32( int* out )
    {
        uint32 v = 0;
        if ( !U32( &v ) )
            return false;
        *out = static_cast<int>( v );
        return true;
    }

    bool F32( float* out )
    {
        uint32 v = 0;
        if ( !U32( &v ) )
            return false;
        std::memcpy( out, &v, sizeof( v ) );
        return true;
    }

    bool Str( std::string* out )
    {
        int start = pos;
        while ( pos < size && data[pos] != 0 )
            ++pos;
        if ( pos >= size )
            return false;
        *out = std::string( reinterpret_cast<const char*>( data + start ), static_cast<size_t>( pos - start ) );
        ++pos; // NUL
        return true;
    }

    bool Skip( int count )
    {
        if ( pos + count > size )
            return false;
        pos += count;
        return true;
    }
};

bool ParseInfo( const unsigned char* data, int size, uint32 fromIP, uint16 fromPort, int ping, GServerItem* out )
{
    if ( !data || !out || size < 6 )
        return false;
    if ( memcmp( data, "\xFF\xFF\xFF\xFF", 4 ) != 0 )
        return false;

    Reader r = { data, size, 4 };
    unsigned char type = 0;
    if ( !r.Byte( &type ) )
        return false;

    std::string address, name, map, folder, game;
    int players = 0, maxPlayers = 0, bots = 0, protocol = 0;
    bool password = false, secure = false;
    uint32 appId = 10;

    if ( type == 'I' ) // Source A2S_INFO response
    {
        unsigned char protocolByte = 0;
        if ( !r.Byte( &protocolByte ) )
            return false;
        protocol = protocolByte;
        if ( !r.Str( &name ) || !r.Str( &map ) || !r.Str( &folder ) || !r.Str( &game ) )
            return false;
        uint16 app = 0;
        if ( !r.U16( &app ) )
            return false;
        appId = app ? app : 10;
        unsigned char p = 0, m = 0, b = 0;
        if ( !r.Byte( &p ) || !r.Byte( &m ) || !r.Byte( &b ) )
            return false;
        players = p;
        maxPlayers = m;
        bots = b;
        unsigned char serverType = 0, platform = 0, pw = 0, vac = 0;
        if ( !r.Byte( &serverType ) || !r.Byte( &platform ) || !r.Byte( &pw ) || !r.Byte( &vac ) )
            return false;
        password = pw != 0;
        secure = vac != 0;
        std::string version;
        r.Str( &version ); // версионирование не нужно, отсутствие не ошибка
    }
    else if ( type == 'm' || type == 'C' ) // GoldSrc detailed ('m') / deprecated ('C')
    {
        if ( !r.Str( &address ) || !r.Str( &name ) || !r.Str( &map ) || !r.Str( &folder ) || !r.Str( &game ) )
            return false;
        unsigned char p = 0, m = 0, proto = 0;
        if ( !r.Byte( &p ) || !r.Byte( &m ) || !r.Byte( &proto ) )
            return false;
        players = p;
        maxPlayers = m;
        protocol = proto;
        if ( type == 'm' )
        {
            unsigned char serverType = 0, platform = 0, pw = 0, isMod = 0;
            if ( !r.Byte( &serverType ) || !r.Byte( &platform ) || !r.Byte( &pw ) || !r.Byte( &isMod ) )
                return false;
            password = pw != 0;
            if ( isMod )
            {
                std::string modUrl, modDl, empty;
                uint32 modVersion = 0, modSize = 0;
                unsigned char svOnly = 0, clDll = 0;
                if ( !r.Str( &modUrl ) || !r.Str( &modDl ) || !r.Str( &empty ) )
                    return false;
                if ( !r.U32( &modVersion ) || !r.U32( &modSize ) || !r.Byte( &svOnly ) || !r.Byte( &clDll ) )
                    return false;
            }
            unsigned char vac = 0;
            if ( !r.Byte( &vac ) )
                return false;
            secure = vac != 0;
            unsigned char botByte = 0;
            if ( r.Byte( &botByte ) )
                bots = botByte;
        }
    }
    else
    {
        return false;
    }

    std::memset( out, 0, sizeof( *out ) );
    out->m_NetAdr.m_unIP = fromIP;
    out->m_NetAdr.m_usConnectionPort = fromPort;
    out->m_NetAdr.m_usQueryPort = fromPort;
    out->m_nPing = ping;
    out->m_bHadSuccessfulResponse = true;
    out->m_nAppID = appId;
    out->m_nPlayers = players;
    out->m_nMaxPlayers = maxPlayers;
    out->m_nBotPlayers = bots;
    out->m_bPassword = password;
    out->m_bSecure = secure;
    out->m_nServerVersion = protocol;
    CopyStr( out->m_szServerName, sizeof( out->m_szServerName ), name );
    CopyStr( out->m_szMap, sizeof( out->m_szMap ), map );
    CopyStr( out->m_szGameDir, sizeof( out->m_szGameDir ), folder );
    CopyStr( out->m_szGameDescription, sizeof( out->m_szGameDescription ), game );

    return true;
}

bool ParsePlayers( const unsigned char* data, int size, std::vector<PlayerEntry>* out )
{
    if ( !data || !out || size < 6 || memcmp( data, "\xFF\xFF\xFF\xFF", 4 ) != 0 )
        return false;
    Reader r = { data, size, 4 };
    unsigned char type = 0, count = 0;
    if ( !r.Byte( &type ) || type != 'D' || !r.Byte( &count ) )
        return false;
    out->clear();
    for ( int i = 0; i < count; ++i )
    {
        unsigned char index = 0;
        PlayerEntry entry = {};
        entry.score = 0;
        entry.time = 0.f;
        if ( !r.Byte( &index ) || !r.Str( &entry.name ) || !r.I32( &entry.score ) || !r.F32( &entry.time ) )
            return false;
        out->push_back( entry );
    }
    return true;
}

bool ParseRules( const unsigned char* data, int size, std::vector<RuleEntry>* out )
{
    if ( !data || !out || size < 7 || memcmp( data, "\xFF\xFF\xFF\xFF", 4 ) != 0 )
        return false;
    Reader r = { data, size, 4 };
    unsigned char type = 0;
    if ( !r.Byte( &type ) || type != 'E' )
        return false;
    uint16 count = 0;
    if ( !r.U16( &count ) )
        return false;
    out->clear();
    for ( int i = 0; i < count; ++i )
    {
        RuleEntry entry;
        if ( !r.Str( &entry.key ) || !r.Str( &entry.value ) )
            return false;
        out->push_back( entry );
    }
    return true;
}

// Точный замер пинга через QueryPerformanceCounter (GetTickCount даёт
// квант ~15мс и нули, а ServerBrowser показывает latency как есть).
int PingNowMs( LARGE_INTEGER start, LARGE_INTEGER end )
{
    static const LARGE_INTEGER freq = []
    {
        LARGE_INTEGER value = {};
        QueryPerformanceFrequency( &value );
        return value;
    }();
    if ( freq.QuadPart == 0 )
        return 1;
    double ms = static_cast<double>( end.QuadPart - start.QuadPart ) * 1000.0 / static_cast<double>( freq.QuadPart );
    int v = static_cast<int>( ms + 0.5 );
    if ( v < 1 )
        v = 1;
    if ( v > 9999 )
        v = 9999;
    return v;
}

void AddServer( Request* request, const GServerItem& item )
{
    const uint64 key = ( static_cast<uint64>( item.m_NetAdr.m_unIP ) << 32 ) | item.m_NetAdr.m_usConnectionPort;
    EnterCriticalSection( &request->lock );
    if ( request->serverKeys.insert( key ).second )
        request->servers.push_back( item );
    LeaveCriticalSection( &request->lock );
}

// A2S_INFO: FF FF FF FF 'T' "Source Engine Query\0"
const unsigned char kInfoQuery[] = {
    0xFF, 0xFF, 0xFF, 0xFF, 'T', 'S', 'o', 'u', 'r', 'c', 'e', ' ', 'E', 'n', 'g', 'i', 'n', 'e', ' ',
    'Q', 'u', 'e', 'r', 'y', '\0'
};
// Legacy fallback для серверов, не понимающих 'T': FF FF FF FF "details\0"
const unsigned char kDetailsQuery[] = { 0xFF, 0xFF, 0xFF, 0xFF, 'd', 'e', 't', 'a', 'i', 'l', 's', '\0' };

void LanBroadcastQuery( Request* request );
void InternetQuery( const RequestPtr& request );
void AddressQuery( const RequestPtr& request );

DWORD WINAPI QueryThread( LPVOID parameter )
{
    std::unique_ptr<RequestThreadJob> job( static_cast<RequestThreadJob*>( parameter ) );
    Request* request = job->request.get();
    Sleep( 120 );
    if ( InterlockedCompareExchange( &request->cancelled, 0, 0 ) )
    {
        InterlockedExchange( &request->refreshing, 0 );
        return 0;
    }

    WSADATA wsa = {};
    if ( WSAStartup( MAKEWORD( 2, 2 ), &wsa ) != 0 )
    {
        InterlockedExchange( &request->refreshing, 0 );
        return 0;
    }

    if ( !request->endpoints.empty() )
        AddressQuery( job->request );
    else if ( request->lanOnly )
        LanBroadcastQuery( request );
    else
    {
        InternetQuery( job->request );
        // Нет интернета / мастера не ответили — показываем хотя бы LAN,
        // как раньше, а не пустой список с ошибкой мастера.
        bool empty = false;
        EnterCriticalSection( &request->lock );
        empty = request->servers.empty();
        LeaveCriticalSection( &request->lock );
        if ( empty && !InterlockedCompareExchange( &request->cancelled, 0, 0 ) )
            LanBroadcastQuery( request );
    }

    WSACleanup();
    InterlockedExchange( &request->refreshing, 0 );
    return 0;
}

void LanBroadcastQuery( Request* request )
{
    SOCKET sock = socket( AF_INET, SOCK_DGRAM, IPPROTO_UDP );
    if ( sock == INVALID_SOCKET )
        return;

    BOOL broadcast = TRUE;
    setsockopt( sock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>( &broadcast ), sizeof( broadcast ) );

    sockaddr_in local = {};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = INADDR_ANY;
    local.sin_port = 0;
    bind( sock, reinterpret_cast<sockaddr*>( &local ), sizeof( local ) );

    sockaddr_in target = {};
    target.sin_family = AF_INET;
    target.sin_port = htons( 27015 );
    target.sin_addr.s_addr = INADDR_BROADCAST;

    const DWORD started = GetTickCount();
    LARGE_INTEGER qpcStart = {};
    QueryPerformanceCounter( &qpcStart );
    int sent = 0;
    while ( !InterlockedCompareExchange( &request->cancelled, 0, 0 ) )
    {
        const DWORD elapsed = GetTickCount() - started;
        if ( sent < 3 && elapsed >= static_cast<DWORD>( sent ) * 350 )
        {
            sendto( sock, reinterpret_cast<const char*>( kInfoQuery ), sizeof( kInfoQuery ), 0,
                    reinterpret_cast<const sockaddr*>( &target ), sizeof( target ) );
            // Дублируем legacy-запросом: серверы без Steam понимают только его.
            sendto( sock, reinterpret_cast<const char*>( kDetailsQuery ), sizeof( kDetailsQuery ), 0,
                    reinterpret_cast<const sockaddr*>( &target ), sizeof( target ) );
            ++sent;
        }
        if ( elapsed > 1300 )
            break;

        fd_set readSet;
        FD_ZERO( &readSet );
        FD_SET( sock, &readSet );
        timeval timeout = {};
        timeout.tv_usec = 100 * 1000;
        if ( select( 0, &readSet, nullptr, nullptr, &timeout ) <= 0 )
            continue;

        unsigned char buffer[4096];
        sockaddr_in from = {};
        int fromSize = sizeof( from );
        int received = recvfrom( sock, reinterpret_cast<char*>( buffer ), sizeof( buffer ), 0,
                                 reinterpret_cast<sockaddr*>( &from ), &fromSize );
        if ( received <= 0 )
            continue;

        GServerItem item = {};
        LARGE_INTEGER qpcNow = {};
        QueryPerformanceCounter( &qpcNow );
        if ( ParseInfo( buffer, received, ntohl( from.sin_addr.s_addr ), ntohs( from.sin_port ), PingNowMs( qpcStart, qpcNow ), &item ) )
            AddServer( request, item );
    }

    closesocket( sock );
}

// ---------------------------------------------------------------------------
// Точечные запросы к одному серверу: ping / players / rules.
// ---------------------------------------------------------------------------
constexpr int SPLIT_PAYLOAD_BYTES = 1391;

bool SendAndRecv( SOCKET sock, const unsigned char* query, int querySize, const sockaddr_in& target,
                  unsigned char* buffer, int bufferSize, int* received, DWORD timeoutMs,
                  volatile LONG* cancelled = nullptr )
{
    *received = 0;
    if ( cancelled && InterlockedCompareExchange( cancelled, 0, 0 ) )
        return false;
    if ( sendto( sock, reinterpret_cast<const char*>( query ), querySize, 0,
                 reinterpret_cast<const sockaddr*>( &target ), sizeof( target ) ) == SOCKET_ERROR )
        return false;
    const DWORD deadline = GetTickCount() + timeoutMs;
    // GoldSrc split-пакеты (ответ > 1400 байт, напр. rules): FE FF FF FF,
    // sequenceNumber int32, packetID byte = count | (number << 4), payload 1391.
    // Собираем фрагменты с одним sequence до полного набора.
    uint32_t splitSeq = 0;
    int splitCount = 0;
    std::vector<std::vector<unsigned char>> fragments;
    std::vector<bool> haveFragment;
    bool haveSplit = false;
    unsigned char datagram[8192];
    while ( GetTickCount() < deadline )
    {
        if ( cancelled && InterlockedCompareExchange( cancelled, 0, 0 ) )
            return false;
        fd_set readSet;
        FD_ZERO( &readSet );
        FD_SET( sock, &readSet );
        timeval timeout = {};
        timeout.tv_usec = 200 * 1000;
        if ( select( 0, &readSet, nullptr, nullptr, &timeout ) <= 0 )
            continue;
        sockaddr_in from = {};
        int fromSize = sizeof( from );
        int n = recvfrom( sock, reinterpret_cast<char*>( datagram ), sizeof( datagram ), 0,
                          reinterpret_cast<sockaddr*>( &from ), &fromSize );
        if ( n <= 0 )
            continue;
        // Сокет переиспользуется между запросами: запоздавший ответ от
        // предыдущего сервера нельзя засчитывать текущему (иначе неверные
        // имя/игроки и пинг 0-1мс, как в Valve-браузере не бывает).
        if ( from.sin_addr.s_addr != target.sin_addr.s_addr || from.sin_port != target.sin_port )
            continue;
        bool isSplit = n >= 9 && datagram[0] == 0xFE && datagram[1] == 0xFF && datagram[2] == 0xFF && datagram[3] == 0xFF;
        if ( !isSplit )
        {
            if ( n > bufferSize )
                n = bufferSize;
            memcpy( buffer, datagram, static_cast<size_t>( n ) );
            *received = n;
            return true;
        }
        uint32_t seq = 0;
        memcpy( &seq, datagram + 4, 4 );
        unsigned char packetId = datagram[8];
        int count = packetId & 0x0F;
        int number = packetId >> 4;
        if ( count <= 0 || count > 15 || number >= count || n <= 9
             || static_cast<size_t>( n - 9 ) > SPLIT_PAYLOAD_BYTES
             || ( number != count - 1 && n - 9 != SPLIT_PAYLOAD_BYTES ) )
            continue;
        if ( !haveSplit || seq != splitSeq )
        {
            haveSplit = true;
            splitSeq = seq;
            splitCount = count;
            fragments.assign( static_cast<size_t>( count ), {} );
            haveFragment.assign( static_cast<size_t>( count ), false );
        }
        if ( count != splitCount )
            continue;
        fragments[static_cast<size_t>( number )].assign( datagram + 9, datagram + n );
        haveFragment[static_cast<size_t>( number )] = true;
        bool complete = true;
        int total = 0;
        for ( int i = 0; i < splitCount; ++i )
        {
            if ( !haveFragment[static_cast<size_t>( i )] )
            {
                complete = false;
                break;
            }
            total += static_cast<int>( fragments[static_cast<size_t>( i )].size() );
        }
        if ( !complete )
            continue;
        if ( total > bufferSize )
            return false;
        int offset = 0;
        for ( int i = 0; i < splitCount; ++i )
        {
            memcpy( buffer + offset, fragments[static_cast<size_t>( i )].data(), fragments[static_cast<size_t>( i )].size() );
            offset += static_cast<int>( fragments[static_cast<size_t>( i )].size() );
        }
        *received = total;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Internet: запрос к общественным мастер-серверам + опрос списка.
// Мастера Valve (hl1master.steampowered.com) давно не резолвятся, поэтому
// спрашиваем живые сообщества: ms.cs16.net / ms.tsarvar.com / ms.tvar.me.
// Протокол мастера (Valve Master Server Query Protocol):
//   запрос:  FF FF FF FF '1' region(0xFF=all) "lastIP:lastPort\0" "\gamedir\cstrike\0"
//   ответ:   FF FF FF FF 'f' 0x0A (IP:port)*6байт..., запись 0.0.0.0:0 = конец
// Ответ мастера — только адреса; данные о серверах берём A2S_INFO ('T')
// с каждого, как это делает настоящий steam_api.dll.
// ---------------------------------------------------------------------------
struct MasterTarget
{
    uint32 ip; // host order
    uint16 port;
    uint16 connectionPort = 0;
    std::string requestedAddress;
    int players = -1; // CN build: Web API metadata, -1 = unknown
    int region = -1;  // CN build: Web API region code, 4 = Asia
};

struct InternetJob
{
    RequestPtr request;
    std::vector<MasterTarget> targets;
    volatile LONG nextIndex = 0;
    DWORD deadline; // GetTickCount() крайнего срока взятия новых заданий
};

struct InternetWorkerJob
{
    std::shared_ptr<InternetJob> job;
};

void QueryTargets( const std::shared_ptr<InternetJob>& job, int maxWorkers, DWORD timeout );

bool QueryServerInfo( SOCKET socket, const sockaddr_in& target, volatile LONG* cancelled, GServerItem& item )
{
    unsigned char buffer[8192];
    int received = 0;
    LARGE_INTEGER start = {}, end = {};
    const uint32 ip = ntohl( target.sin_addr.s_addr );
    const uint16 port = ntohs( target.sin_port );
    QueryPerformanceCounter( &start );
    if ( SendAndRecv( socket, kInfoQuery, sizeof( kInfoQuery ), target, buffer, sizeof( buffer ), &received, 900, cancelled ) )
    {
        if ( received >= 9 && std::memcmp( buffer, "\xFF\xFF\xFF\xFF" "A", 5 ) == 0 )
        {
            unsigned char request[sizeof( kInfoQuery ) + 4];
            std::memcpy( request, kInfoQuery, sizeof( kInfoQuery ) );
            std::memcpy( request + sizeof( kInfoQuery ), buffer + 5, 4 );
            SendAndRecv( socket, request, sizeof( request ), target, buffer, sizeof( buffer ), &received, 700, cancelled );
        }
        QueryPerformanceCounter( &end );
        if ( ParseInfo( buffer, received, ip, port, PingNowMs( start, end ), &item ) )
            return true;
    }
    if ( InterlockedCompareExchange( cancelled, 0, 0 ) )
        return false;
    QueryPerformanceCounter( &start );
    if ( !SendAndRecv( socket, kDetailsQuery, sizeof( kDetailsQuery ), target, buffer, sizeof( buffer ), &received, 500, cancelled ) )
        return false;
    QueryPerformanceCounter( &end );
    return ParseInfo( buffer, received, ip, port, PingNowMs( start, end ), &item );
}

std::string FormatAddr( uint32 ipHost, uint16 portHost )
{
    char buf[32];
    snprintf( buf, sizeof( buf ), "%u.%u.%u.%u:%u", ( ipHost >> 24 ) & 0xFF, ( ipHost >> 16 ) & 0xFF,
             ( ipHost >> 8 ) & 0xFF, ipHost & 0xFF, static_cast<unsigned>( portHost ) );
    return std::string( buf );
}

// CN build: error reporting for master queries so steam_backend.log shows
// why a master returned nothing (dns / timeout / bad reply).
struct MasterQueryError
{
    const char* reason = "none"; // none | dns | socket | timeout | bad_reply | cancelled
    int bytes = 0;               // total bytes received from the master port
    int ignored = 0;             // packets dropped by source-port check
};

int QueryMaster( const char* host, uint16 port, uint8 region, const char* filter,
                 std::vector<MasterTarget>* out, Request* request,
                 int pages = 10, DWORD timeoutMs = 1800, MasterQueryError* error = nullptr )
{
    if ( InterlockedCompareExchange( &request->cancelled, 0, 0 ) )
        return 0;
    addrinfo hints = {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    char service[6];
    snprintf( service, sizeof( service ), "%u", static_cast<unsigned>( port ) );
    addrinfo* entries = nullptr;
    if ( getaddrinfo( host, service, &hints, &entries ) != 0 )
    {
        if ( error )
            error->reason = "dns";
        return 0;
    }
    sockaddr_in master = *reinterpret_cast<const sockaddr_in*>( entries->ai_addr );
    freeaddrinfo( entries );
    if ( InterlockedCompareExchange( &request->cancelled, 0, 0 ) )
        return 0;

    SOCKET sock = socket( AF_INET, SOCK_DGRAM, IPPROTO_UDP );
    if ( sock == INVALID_SOCKET )
    {
        if ( error )
            error->reason = "socket";
        return 0;
    }
    sockaddr_in local = {};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = INADDR_ANY;
    bind( sock, reinterpret_cast<sockaddr*>( &local ), sizeof( local ) );

    int found = 0;
    bool sawReply = false;
    std::string last = "0.0.0.0:0";
    std::unordered_set<uint64> seen;
    seen.reserve( out->size() + 256 );
    for ( const MasterTarget& target : *out )
        seen.insert( ( static_cast<uint64>( target.ip ) << 32 ) | target.port );
    for ( int chunk = 0; chunk < pages; ++chunk )
    {
        if ( InterlockedCompareExchange( &request->cancelled, 0, 0 ) )
            break;
        // Standard Master Server Query packet: '1' + region + seed + filter.
        // No FF FF FF FF prefix (that only appears in replies); Valve's
        // hl2master strictly drops requests starting with 0xFF, while the
        // community masters tolerated the old upstream prefix.
        std::string packet;
        packet += '1';
        packet += static_cast<char>( region ); // 0x04 = Asia, 0xFF = all
        packet += last;
        packet += '\0';
        packet += filter;
        packet += '\0';
        sendto( sock, packet.data(), static_cast<int>( packet.size() ), 0,
                reinterpret_cast<const sockaddr*>( &master ), sizeof( master ) );

        unsigned char buffer[8192];
        int received = 0;
        const DWORD deadline = GetTickCount() + timeoutMs;
        while ( GetTickCount() < deadline )
        {
            if ( InterlockedCompareExchange( &request->cancelled, 0, 0 ) )
                break;
            fd_set readSet;
            FD_ZERO( &readSet );
            FD_SET( sock, &readSet );
            timeval timeout = {};
            timeout.tv_usec = 300 * 1000;
            if ( select( 0, &readSet, nullptr, nullptr, &timeout ) <= 0 )
                continue;
            sockaddr_in from = {};
            int fromSize = sizeof( from );
            received = recvfrom( sock, reinterpret_cast<char*>( buffer ), sizeof( buffer ), 0,
                                 reinterpret_cast<sockaddr*>( &from ), &fromSize );
            // CN build: only verify the source port. hl2master is a
            // load-balanced hostname and may reply from a different IP
            // than the first getaddrinfo result.
            if ( received > 0 && from.sin_port != master.sin_port )
            {
                if ( error )
                    ++error->ignored;
                received = 0;
            }
            if ( received > 0 )
            {
                if ( error )
                    error->bytes += received;
                break;
            }
        }
        if ( received < 6 || memcmp( buffer, "\xFF\xFF\xFF\xFF", 4 ) != 0 || buffer[4] != 'f' || buffer[5] != 0x0A )
        {
            if ( error && received > 0 )
                error->reason = "bad_reply";
            break;
        }
        sawReply = true;

        bool terminated = false;
        uint32 lastIp = 0;
        uint16 lastPort = 0;
        for ( int off = 6; off + 6 <= received; off += 6 )
        {
            uint32 ip = ( static_cast<uint32>( buffer[off] ) << 24 ) | ( static_cast<uint32>( buffer[off + 1] ) << 16 )
                        | ( static_cast<uint32>( buffer[off + 2] ) << 8 ) | buffer[off + 3];
            uint16 prt = static_cast<uint16>( ( buffer[off + 4] << 8 ) | buffer[off + 5] );
            if ( ip == 0 && prt == 0 )
            {
                terminated = true;
                break;
            }
            if ( seen.insert( ( static_cast<uint64>( ip ) << 32 ) | prt ).second )
            {
                out->push_back( { ip, prt, 0, {} } );
                ++found;
            }
            lastIp = ip;
            lastPort = prt;
        }
        if ( terminated || lastIp == 0 )
            break;
        std::string next = FormatAddr( lastIp, lastPort );
        if ( next == last )
            break;
        last = next;
    }
    closesocket( sock );
    if ( error && !sawReply && std::strcmp( error->reason, "none" ) == 0 )
        error->reason = InterlockedCompareExchange( &request->cancelled, 0, 0 ) ? "cancelled" : "timeout";
    return found;
}

DWORD WINAPI InternetWorkerThread( LPVOID parameter )
{
    std::unique_ptr<InternetWorkerJob> threadJob( static_cast<InternetWorkerJob*>( parameter ) );
    std::shared_ptr<InternetJob> job = threadJob->job;
    Request* request = job->request.get();
    SOCKET sock = socket( AF_INET, SOCK_DGRAM, IPPROTO_UDP );
    if ( sock == INVALID_SOCKET )
        return 0;
    sockaddr_in local = {};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = INADDR_ANY;
    bind( sock, reinterpret_cast<sockaddr*>( &local ), sizeof( local ) );

    for ( ;; )
    {
        if ( InterlockedCompareExchange( &request->cancelled, 0, 0 ) )
            break;
        if ( static_cast<LONG>( GetTickCount() - job->deadline ) > 0 )
            break; // время вышло (знаковая арифметика DWORD)
        LONG index = InterlockedIncrement( &job->nextIndex ) - 1;
        if ( index < 0 || index >= static_cast<LONG>( job->targets.size() ) )
            break;
        const MasterTarget& target = job->targets[static_cast<size_t>( index )];
        sockaddr_in addr = {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl( target.ip );
        addr.sin_port = htons( target.port );
        GServerItem item = {};
        // В Internet-список не берём пустые серверы: по жалобе игрока список
        // забивался серверами с 0 игроков ("нифига людей не показывает").
        // Серверы только с ботами тоже не берём: ServerBrowser показывает
        // людей как players-bots, и такой сервер выглядит пустым.
        // LAN-вкладка не затронута — там пустые серверы видны как раньше.
        bool responded = QueryServerInfo( sock, addr, &request->cancelled, item );
        if ( !responded && target.connectionPort && target.connectionPort != target.port &&
             !InterlockedCompareExchange( &request->cancelled, 0, 0 ) )
        {
            addr.sin_port = htons( target.connectionPort );
            responded = QueryServerInfo( sock, addr, &request->cancelled, item );
        }
        if ( responded &&
             ( target.connectionPort || item.m_nPlayers - item.m_nBotPlayers > 0 ) )
        {
            if ( target.connectionPort )
            {
                item.m_NetAdr.m_usConnectionPort = target.connectionPort;
                CopyStr( item.m_szRequestedAddress, sizeof( item.m_szRequestedAddress ), target.requestedAddress );
            }
            AddServer( request, item );
        }
    }
    closesocket( sock );
    return 0;
}

// ---------------------------------------------------------------------------
// CN build: Steam Web API server list (IGameServersService/GetServerList).
// Valve shut down the legacy hl2master (its hostname no longer resolves),
// so servers registered with Steam -- including Chinese community servers
// -- are only reachable through the Web API, the same source cs16browser
// uses. Needs the user's own Steam Web API key from cs16_profile.ini
// (steam_api_key=...); no key is built in, and without one this source is
// skipped silently. The key is never written to the log.
// ---------------------------------------------------------------------------
std::string ReadSteamApiKey()
{
    // Same lookup order as offline_identity.cpp LoadProfileFile().
    FILE* file = fopen( "steam_user_data\\profile.ini", "rt" );
    if ( !file )
        file = fopen( "cs16_profile.ini", "rt" );
    if ( !file )
        return std::string();
    std::string result;
    char line[512];
    while ( fgets( line, sizeof( line ), file ) )
    {
        char* eq = strchr( line, '=' );
        if ( !eq )
            continue;
        *eq = '\0';
        char* key = line;
        char* value = eq + 1;
        while ( *key == ' ' || *key == '\t' )
            ++key;
        size_t keyLen = strlen( key );
        while ( keyLen > 0 && ( key[keyLen - 1] == ' ' || key[keyLen - 1] == '\t' ) )
            key[--keyLen] = '\0';
        if ( _stricmp( key, "steam_api_key" ) != 0 )
            continue;
        while ( *value == ' ' || *value == '\t' || *value == '"' )
            ++value;
        size_t valueLen = strlen( value );
        while ( valueLen > 0 && ( value[valueLen - 1] == '\r' || value[valueLen - 1] == '\n'
                                  || value[valueLen - 1] == ' ' || value[valueLen - 1] == '\t'
                                  || value[valueLen - 1] == '"' ) )
            value[--valueLen] = '\0';
        result.assign( value, valueLen );
        break;
    }
    fclose( file );
    return result;
}

int QueryWebApi( std::vector<MasterTarget>* out, Request* request )
{
    const std::string apiKey = ReadSteamApiKey();
    if ( apiKey.empty() )
    {
        SB_Log( "mm: webapi found=0 total=%zu err=no_key", out->size() );
        return 0;
    }
    for ( char c : apiKey )
    {
        const bool ok = ( c >= '0' && c <= '9' ) || ( c >= 'a' && c <= 'z' ) || ( c >= 'A' && c <= 'Z' );
        if ( !ok )
        {
            SB_Log( "mm: webapi found=0 total=%zu err=bad_key_format", out->size() );
            return 0;
        }
    }
    if ( InterlockedCompareExchange( &request->cancelled, 0, 0 ) )
        return 0;

    std::string path = "/IGameServersService/GetServerList/v1/?key=" + apiKey
                       + "&filter=%5Cappid%5C10&limit=10000";
    std::wstring widePath( path.begin(), path.end() );

    // Automatic proxy so a system-proxy setup (e.g. v2rayN) is honoured;
    // api.steampowered.com is often unreachable direct from CN networks.
    HINTERNET session = WinHttpOpen( L"CS-OpenClient-CN", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0 );
    if ( !session )
    {
        SB_Log( "mm: webapi found=0 total=%zu err=winhttp_open_%lu", out->size(), GetLastError() );
        return 0;
    }
    WinHttpSetTimeouts( session, 5000, 5000, 10000, 15000 );
    HINTERNET connect = WinHttpConnect( session, L"api.steampowered.com", INTERNET_DEFAULT_HTTPS_PORT, 0 );
    HINTERNET httpRequest = connect
        ? WinHttpOpenRequest( connect, L"GET", widePath.c_str(), nullptr, WINHTTP_NO_REFERER,
                              WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE )
        : nullptr;
    std::string body;
    DWORD status = 0;
    DWORD winErr = 0;
    if ( httpRequest && WinHttpSendRequest( httpRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0 )
         && WinHttpReceiveResponse( httpRequest, nullptr ) )
    {
        DWORD statusSize = sizeof( status );
        WinHttpQueryHeaders( httpRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             nullptr, &status, &statusSize, nullptr );
        if ( status == 200 )
        {
            char buf[16384];
            DWORD read = 0;
            while ( body.size() < 8 * 1024 * 1024
                    && WinHttpReadData( httpRequest, buf, sizeof( buf ), &read ) && read > 0 )
            {
                body.append( buf, read );
                if ( InterlockedCompareExchange( &request->cancelled, 0, 0 ) )
                    break;
            }
        }
    }
    else
    {
        winErr = GetLastError();
    }
    if ( httpRequest )
        WinHttpCloseHandle( httpRequest );
    if ( connect )
        WinHttpCloseHandle( connect );
    WinHttpCloseHandle( session );

    if ( status != 200 )
    {
        if ( status != 0 )
            SB_Log( "mm: webapi found=0 total=%zu err=http_%lu", out->size(), status );
        else
            SB_Log( "mm: webapi found=0 total=%zu err=winhttp_%lu", out->size(), winErr );
        return 0;
    }

    // Minimal JSON scan: every server object carries "addr":"ip:port".
    std::unordered_set<uint64> seen;
    seen.reserve( out->size() + 1024 );
    for ( const MasterTarget& target : *out )
        seen.insert( ( static_cast<uint64>( target.ip ) << 32 ) | target.port );
    int found = 0;
    const char* cursor = body.c_str();
    while ( const char* hit = strstr( cursor, "\"addr\"" ) )
    {
        cursor = hit + 6;
        const char* colon = strchr( cursor, ':' );
        if ( !colon )
            break;
        const char* open = strchr( colon, '"' );
        if ( !open )
            break;
        const char* close = strchr( open + 1, '"' );
        if ( !close )
            break;
        cursor = close + 1;
        unsigned a = 0, b = 0, c = 0, d = 0, prt = 0;
        if ( sscanf( open + 1, "%u.%u.%u.%u:%u", &a, &b, &c, &d, &prt ) != 5 )
            continue;
        if ( a > 255 || b > 255 || c > 255 || d > 255 || prt == 0 || prt > 65535 )
            continue;
        const uint32 ip = ( a << 24 ) | ( b << 16 ) | ( c << 8 ) | d;
        if ( ip == 0 )
            continue;
        // CN build: pull players/region from the same JSON object so the
        // A2S queue can verify Asian and populated servers first. The
        // master-style filter has no documented region key, so the
        // global list is fetched once and prioritised locally instead
        // of gambling on an undocumented \region\ filter.
        int players = -1;
        int region = -1;
        const char* segmentEnd = strstr( cursor, "\"addr\"" );
        if ( !segmentEnd )
            segmentEnd = body.c_str() + body.size();
        const char* playersHit = strstr( cursor, "\"players\":" );
        if ( playersHit && playersHit < segmentEnd )
            sscanf( playersHit + 10, "%d", &players );
        const char* regionHit = strstr( cursor, "\"region\":" );
        if ( regionHit && regionHit < segmentEnd )
            sscanf( regionHit + 9, "%d", &region );
        if ( seen.insert( ( static_cast<uint64>( ip ) << 32 ) | static_cast<uint16>( prt ) ).second )
        {
            out->push_back( { ip, static_cast<uint16>( prt ), 0, {}, players, region } );
            ++found;
        }
    }
    // CN build: Asia first, then most populated. Empty servers are
    // filtered out of the Internet list anyway, so verifying them last
    // means the deadline truncates empties, not playable servers.
    std::stable_sort( out->begin(), out->end(),
        []( const MasterTarget& lhs, const MasterTarget& rhs ) {
            const bool lhsAsia = lhs.region == 4;
            const bool rhsAsia = rhs.region == 4;
            if ( lhsAsia != rhsAsia )
                return lhsAsia;
            return lhs.players > rhs.players;
        } );
    int asia = 0;
    for ( const MasterTarget& target : *out )
        if ( target.region == 4 )
            ++asia;
    SB_Log( "mm: webapi found=%d total=%zu asia=%d err=none bytes=%zu", found, out->size(), asia, body.size() );
    return found;
}

// CN build: community masters queried in parallel (each into its own
// vector, merged afterwards). Sequentially they cost ~14s before A2S
// even started; in parallel the slowest one bounds the stage.
struct MasterThreadJob
{
    const char* host;
    uint16 port;
    uint8 region;
    int pages;
    const char* filter;
    DWORD timeoutMs;
    Request* request;
    std::vector<MasterTarget> targets;
    MasterQueryError error;
    int found = 0;
};

DWORD WINAPI MasterQueryThread( LPVOID parameter )
{
    MasterThreadJob* job = static_cast<MasterThreadJob*>( parameter );
    job->found = QueryMaster( job->host, job->port, job->region, job->filter,
                              &job->targets, job->request, job->pages, job->timeoutMs, &job->error );
    return 0;
}

size_t CountShown( const RequestPtr& request )
{
    EnterCriticalSection( &request->lock );
    const size_t shown = request->servers.size();
    LeaveCriticalSection( &request->lock );
    return shown;
}

void InternetQuery( const RequestPtr& request )
{
    // CN build stage 1: Steam Web API list (servers registered with
    // Steam, including Chinese ones), A2S-verified immediately so a
    // usable list appears in seconds. The UI pump already publishes
    // rows incrementally while refreshing. Valve's hl2master entry was
    // removed in build 4: the hostname no longer resolves.
    static const struct { const char* host; uint16 port; uint8 region; int pages; const char* filter; DWORD timeoutMs; } kMasters[] = {
        { "ms.varq.net", 27010, 0xFF, 8, "\\gamedir\\cstrike", 1800 },
        { "ms.cs16.net", 27010, 0xFF, 4, "\\gamedir\\cstrike", 1800 },
        { "ms.tsarvar.com", 27010, 0xFF, 8, "\\gamedir\\cstrike", 1800 },
        { "ms.tvar.me", 27010, 0xFF, 8, "\\gamedir\\cstrike", 1800 },
    };
    const DWORD started = GetTickCount();
    std::shared_ptr<InternetJob> job( new ( std::nothrow ) InternetJob() );
    if ( !job )
        return;
    job->request = request;
    job->nextIndex = 0;
    QueryWebApi( &job->targets, request.get() );
    SB_Log( "mm: stage webapi targets=%zu ms=%lu", job->targets.size(),
            static_cast<unsigned long>( GetTickCount() - started ) );
    if ( !job->targets.empty() && !InterlockedCompareExchange( &request->cancelled, 0, 0 ) )
    {
        // 128 workers (was 64): each holds one UDP socket; the burst is
        // ~10k small queries, well within home NAT table limits.
        QueryTargets( job, 128, 12000 );
        SB_Log( "mm: stage a2s-webapi shown=%zu ms=%lu", CountShown( request ),
                static_cast<unsigned long>( GetTickCount() - started ) );
    }
    if ( InterlockedCompareExchange( &request->cancelled, 0, 0 ) )
        return;

    // CN build stage 2: community masters in parallel, merged and
    // de-duplicated against stage 1, then A2S for the new addresses
    // only. They no longer block the first usable list.
    MasterThreadJob masterJobs[4];
    HANDLE masterThreads[4] = {};
    for ( size_t i = 0; i < 4; ++i )
    {
        masterJobs[i] = { kMasters[i].host, kMasters[i].port, kMasters[i].region,
                          kMasters[i].pages, kMasters[i].filter, kMasters[i].timeoutMs,
                          request.get(), {}, {}, 0 };
        masterThreads[i] = CreateThread( nullptr, 0, MasterQueryThread, &masterJobs[i], 0, nullptr );
        if ( !masterThreads[i] )
            MasterQueryThread( &masterJobs[i] ); // fall back to inline
    }
    for ( size_t i = 0; i < 4; ++i )
        if ( masterThreads[i] )
        {
            WaitForSingleObject( masterThreads[i], INFINITE );
            CloseHandle( masterThreads[i] );
        }
    std::unordered_set<uint64> seen;
    seen.reserve( job->targets.size() + 4096 );
    for ( const MasterTarget& target : job->targets )
        seen.insert( ( static_cast<uint64>( target.ip ) << 32 ) | target.port );
    std::shared_ptr<InternetJob> extra( new ( std::nothrow ) InternetJob() );
    if ( !extra )
        return;
    extra->request = request;
    extra->nextIndex = 0;
    for ( size_t i = 0; i < 4; ++i )
    {
        int added = 0;
        for ( const MasterTarget& target : masterJobs[i].targets )
            if ( seen.insert( ( static_cast<uint64>( target.ip ) << 32 ) | target.port ).second )
            {
                extra->targets.push_back( target );
                ++added;
            }
        SB_Log( "mm: master %s:%u region=0x%02X found=%d total=%zu err=%s bytes=%d ignored=%d",
                masterJobs[i].host, static_cast<unsigned>( masterJobs[i].port ),
                static_cast<unsigned>( masterJobs[i].region ), added,
                job->targets.size() + extra->targets.size(),
                masterJobs[i].error.reason, masterJobs[i].error.bytes, masterJobs[i].error.ignored );
    }
    SB_Log( "mm: stage masters new=%zu ms=%lu", extra->targets.size(),
            static_cast<unsigned long>( GetTickCount() - started ) );
    if ( !extra->targets.empty() && !InterlockedCompareExchange( &request->cancelled, 0, 0 ) )
        QueryTargets( extra, 128, 8000 );
    SB_Log( "mm: list targets=%zu shown=%zu ms=%lu",
            job->targets.size() + extra->targets.size(), CountShown( request ),
            static_cast<unsigned long>( GetTickCount() - started ) );
}

void QueryTargets( const std::shared_ptr<InternetJob>& job, int maxWorkers, DWORD timeout )
{
    job->deadline = GetTickCount() + timeout;
    const int workerCount = ( std::min )( static_cast<int>( job->targets.size() ), maxWorkers );
    std::vector<HANDLE> threads;
    threads.reserve( static_cast<size_t>( workerCount ) );
    for ( int i = 0; i < workerCount; ++i )
    {
        InternetWorkerJob* threadJob = new ( std::nothrow ) InternetWorkerJob();
        if ( !threadJob )
            continue;
        threadJob->job = job;
        HANDLE h = CreateThread( nullptr, 0, InternetWorkerThread, threadJob, 0, nullptr );
        if ( h )
            threads.push_back( h );
        else
            delete threadJob;
    }
    if ( threads.empty() )
        return;
    if ( WaitForMultipleObjects( static_cast<DWORD>( threads.size() ), threads.data(), TRUE, INFINITE )
         != WAIT_OBJECT_0 )
    {
        for ( HANDLE h : threads )
            WaitForSingleObject( h, INFINITE );
    }
    for ( HANDLE h : threads )
        CloseHandle( h );
}

void AddressQuery( const RequestPtr& request )
{
    auto job = std::make_shared<InternetJob>();
    job->request = request;
    for ( const auto& endpoint : request->endpoints )
    {
        if ( InterlockedCompareExchange( &request->cancelled, 0, 0 ) )
            return;
        const size_t colon = endpoint.address.rfind( ':' );
        if ( colon == std::string::npos )
            continue;
        const std::string host = endpoint.address.substr( 0, colon );
        const auto port = static_cast<uint16>( strtoul( endpoint.address.c_str() + colon + 1, nullptr, 10 ) );
        if ( !port )
            continue;
        addrinfo hints = {};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        addrinfo* result = nullptr;
        if ( getaddrinfo( host.c_str(), nullptr, &hints, &result ) != 0 )
            continue;
        const auto* address = reinterpret_cast<const sockaddr_in*>( result->ai_addr );
        job->targets.push_back( { ntohl( address->sin_addr.s_addr ), endpoint.queryPort ? endpoint.queryPort : port,
            port, endpoint.address } );
        freeaddrinfo( result );
    }
    QueryTargets( job, 16, 14000 );
}

DWORD WINAPI ServerQueryThread( LPVOID parameter )
{
    std::unique_ptr<ServerQueryThreadJob> job( static_cast<ServerQueryThreadJob*>( parameter ) );
    ServerQuery* query = job->query.get();
    Sleep( 50 );
    query->ok = false;

    WSADATA wsa = {};
    if ( WSAStartup( MAKEWORD( 2, 2 ), &wsa ) != 0 )
    {
        InterlockedExchange( &query->done, 1 );
        return 0;
    }
    SOCKET sock = socket( AF_INET, SOCK_DGRAM, IPPROTO_UDP );
    if ( sock == INVALID_SOCKET )
    {
        WSACleanup();
        InterlockedExchange( &query->done, 1 );
        return 0;
    }
    sockaddr_in local = {};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = INADDR_ANY;
    bind( sock, reinterpret_cast<sockaddr*>( &local ), sizeof( local ) );

    sockaddr_in target = {};
    target.sin_family = AF_INET;
    target.sin_addr.s_addr = htonl( query->ip );
    target.sin_port = htons( query->port );

    unsigned char buffer[8192];
    int received = 0;
    if ( query->kind == ServerQuery::kPing )
    {
        query->ok = QueryServerInfo( sock, target, &query->cancelled, query->item );
    }
    else
    {
        unsigned char typeByte = query->kind == ServerQuery::kPlayers ? 'U' : 'V';
        // Challenge-протокол: сначала challenge = -1, сервер ответит 'A' + challenge,
        // затем повтор с полученным challenge. Серверы без challenge ответят сразу.
        int32_t challenge = -1;
        for ( int attempt = 0; attempt < 3 && !InterlockedCompareExchange( &query->cancelled, 0, 0 ); ++attempt )
        {
            unsigned char packet[9];
            packet[0] = packet[1] = packet[2] = packet[3] = 0xFF;
            packet[4] = typeByte;
            memcpy( packet + 5, &challenge, 4 );
            if ( !SendAndRecv( sock, packet, sizeof( packet ), target, buffer, sizeof( buffer ), &received, 2000,
                               &query->cancelled ) )
                break;
            if ( received >= 9 && buffer[4] == 'A' )
            {
                memcpy( &challenge, buffer + 5, 4 );
                continue;
            }
            if ( query->kind == ServerQuery::kPlayers )
                query->ok = ParsePlayers( buffer, received, &query->players );
            else
                query->ok = ParseRules( buffer, received, &query->rules );
            break;
        }
        // Legacy fallback без challenge: "players\0" / "rules\0"
        if ( !query->ok && !InterlockedCompareExchange( &query->cancelled, 0, 0 ) )
        {
            const char* legacy = query->kind == ServerQuery::kPlayers ? "players" : "rules";
            unsigned char packet[16];
            packet[0] = packet[1] = packet[2] = packet[3] = 0xFF;
            size_t len = strlen( legacy );
            memcpy( packet + 4, legacy, len );
            packet[4 + len] = '\0';
            if ( SendAndRecv( sock, packet, static_cast<int>( 5 + len ), target, buffer, sizeof( buffer ), &received, 1500,
                              &query->cancelled ) )
            {
                if ( query->kind == ServerQuery::kPlayers )
                    query->ok = ParsePlayers( buffer, received, &query->players );
                else
                    query->ok = ParseRules( buffer, received, &query->rules );
            }
        }
    }

    closesocket( sock );
    WSACleanup();
    InterlockedExchange( &query->done, 1 );
    return 0;
}

ServerQuery* NewServerQuery( ServerQuery::Kind kind, uint32 ip, uint16 port, void* response )
{
    if ( !response || !g_matchmakingActive )
        return nullptr;
    ServerQueryPtr query( new ( std::nothrow ) ServerQuery() );
    if ( !query )
        return nullptr;
    query->kind = kind;
    query->ip = ip;
    query->port = port;
    query->response = response;
    query->id = g_nextQueryId++;
    query->done = 0;
    query->cancelled = 0;
    query->published = 0;
    query->thread = nullptr;
    query->ok = false;

    ServerQueryThreadJob* job = new ( std::nothrow ) ServerQueryThreadJob();
    if ( !job )
        return nullptr;
    job->query = query;
    HANDLE thread = CreateThread( nullptr, 0, ServerQueryThread, job, 0, nullptr );
    if ( !thread )
    {
        delete job;
        return nullptr;
    }
    query->thread = thread;
    g_serverQueries.push_back( query );
    return query.get();
}

void JoinAndClose( HANDLE& thread )
{
    if ( !thread )
        return;
    WaitForSingleObject( thread, INFINITE );
    CloseHandle( thread );
    thread = nullptr;
}

void ReleaseServerQuery( const ServerQueryPtr& query )
{
    if ( !query )
        return;
    InterlockedExchange( &query->cancelled, 1 );
    if ( query->thread && WaitForSingleObject( query->thread, 0 ) == WAIT_OBJECT_0 )
        JoinAndClose( query->thread );
    bool found = false;
    for ( auto it = g_serverQueries.begin(); it != g_serverQueries.end(); ++it )
    {
        if ( it->get() == query.get() )
        {
            g_serverQueries.erase( it );
            found = true;
            break;
        }
    }
    if ( found )
        g_retiredServerQueries.push_back( query );
}

void ReapRetiredQueries()
{
    for ( auto it = g_retiredRequests.begin(); it != g_retiredRequests.end(); )
    {
        const RequestPtr& request = *it;
        if ( InterlockedCompareExchange( &request->refreshing, 0, 0 )
             || ( request->thread && WaitForSingleObject( request->thread, 0 ) != WAIT_OBJECT_0 ) )
        {
            ++it;
            continue;
        }
        JoinAndClose( request->thread );
        it = g_retiredRequests.erase( it );
    }
    for ( auto it = g_retiredServerQueries.begin(); it != g_retiredServerQueries.end(); )
    {
        const ServerQueryPtr& query = *it;
        if ( !InterlockedCompareExchange( &query->done, 0, 0 )
             || ( query->thread && WaitForSingleObject( query->thread, 0 ) != WAIT_OBJECT_0 ) )
        {
            ++it;
            continue;
        }
        JoinAndClose( query->thread );
        it = g_retiredServerQueries.erase( it );
    }
}

bool StartQuery( const RequestPtr& request )
{
    InterlockedExchange( &request->refreshing, 1 );
    InterlockedExchange( &request->cancelled, 0 );
    InterlockedExchange( &request->published, 0 );
    request->dispatched = 0;
    RequestThreadJob* job = new ( std::nothrow ) RequestThreadJob();
    if ( !job )
    {
        InterlockedExchange( &request->refreshing, 0 );
        return false;
    }
    job->request = request;
    HANDLE thread = CreateThread( nullptr, 0, QueryThread, job, 0, nullptr );
    if ( !thread )
    {
        delete job;
        InterlockedExchange( &request->refreshing, 0 );
        return false;
    }
    request->thread = thread;
    return true;
}

RequestPtr FindRequest( void* handle )
{
    for ( const RequestPtr& request : g_requests )
        if ( request.get() == handle )
            return request;
    return RequestPtr();
}

ServerQueryPtr FindServerQuery( int id )
{
    for ( const ServerQueryPtr& query : g_serverQueries )
        if ( query->id == id )
            return query;
    return ServerQueryPtr();
}

void Release( const RequestPtr& request )
{
    if ( !request )
        return;
    InterlockedExchange( &request->cancelled, 1 );
    if ( request->thread && WaitForSingleObject( request->thread, 0 ) == WAIT_OBJECT_0 )
        JoinAndClose( request->thread );
    bool found = false;
    for ( auto it = g_requests.begin(); it != g_requests.end(); ++it )
    {
        if ( it->get() == request.get() )
        {
            g_requests.erase( it );
            found = true;
            break;
        }
    }
    if ( found )
        g_retiredRequests.push_back( request );
}

// ---------------------------------------------------------------------------
// ISteamMatchmakingServers002 — 17 методов, порядок 1:1 с Valve.
// ---------------------------------------------------------------------------
class CMatchmakingServers002
{
public:
    virtual void* RequestInternetServerList( AppId_t iApp, void** ppchFilters, uint32 nFilters, void* pRequestServersResponse )
    {
        (void)iApp;
        (void)ppchFilters;
        (void)nFilters;
        return NewRequest( static_cast<IServerListResponse*>( pRequestServersResponse ), false );
    }

    virtual void* RequestLANServerList( AppId_t iApp, void* pRequestServersResponse )
    {
        (void)iApp;
        return NewRequest( static_cast<IServerListResponse*>( pRequestServersResponse ), true );
    }

    virtual void* RequestFriendsServerList( AppId_t iApp, void** ppchFilters, uint32 nFilters, void* pRequestServersResponse )
    {
        (void)iApp;
        (void)ppchFilters;
        (void)nFilters;
        return NewEmptyRequest( static_cast<IServerListResponse*>( pRequestServersResponse ) );
    }

    virtual void* RequestFavoritesServerList( AppId_t iApp, void** ppchFilters, uint32 nFilters, void* pRequestServersResponse )
    {
        (void)iApp;
        (void)ppchFilters;
        (void)nFilters;
        return NewEmptyRequest( static_cast<IServerListResponse*>( pRequestServersResponse ) );
    }

    virtual void* RequestHistoryServerList( AppId_t iApp, void** ppchFilters, uint32 nFilters, void* pRequestServersResponse )
    {
        (void)iApp;
        (void)ppchFilters;
        (void)nFilters;
        return NewEmptyRequest( static_cast<IServerListResponse*>( pRequestServersResponse ) );
    }

    virtual void* RequestSpectatorServerList( AppId_t iApp, void** ppchFilters, uint32 nFilters, void* pRequestServersResponse )
    {
        (void)iApp;
        (void)ppchFilters;
        (void)nFilters;
        return NewEmptyRequest( static_cast<IServerListResponse*>( pRequestServersResponse ) );
    }

    virtual void ReleaseRequest( void* hServerListRequest )
    {
        Release( FindRequest( hServerListRequest ) );
    }

    virtual void* GetServerDetails( void* hRequest, int iServer )
    {
        RequestPtr request = FindRequest( hRequest );
        if ( !request || iServer < 0 )
            return nullptr;
        EnterCriticalSection( &request->lock );
        if ( InterlockedCompareExchange( &request->cancelled, 0, 0 )
             || iServer >= static_cast<int>( request->servers.size() ) )
        {
            LeaveCriticalSection( &request->lock );
            return nullptr;
        }
        const GServerItem& s = request->servers[static_cast<size_t>( iServer )];
        LeaveCriticalSection( &request->lock );
        return const_cast<GServerItem*>( &s );
    }

    virtual void CancelQuery( void* hRequest )
    {
        RequestPtr request = FindRequest( hRequest );
        if ( request )
            InterlockedExchange( &request->cancelled, 1 );
    }

    virtual void RefreshQuery( void* hRequest )
    {
        RequestPtr request = FindRequest( hRequest );
        if ( !request )
            return;
        InterlockedExchange( &request->cancelled, 1 );
        InterlockedExchange( &request->restartRequested, 1 );
    }

    virtual bool IsRefreshing( void* hRequest )
    {
        RequestPtr request = FindRequest( hRequest );
        return request && InterlockedCompareExchange( &request->refreshing, 0, 0 ) != 0;
    }

    virtual int GetServerCount( void* hRequest )
    {
        RequestPtr request = FindRequest( hRequest );
        if ( !request )
            return 0;
        EnterCriticalSection( &request->lock );
        int count = static_cast<int>( request->servers.size() );
        LeaveCriticalSection( &request->lock );
        return count;
    }

    virtual void RefreshServer( void* hRequest, int iServer )
    {
        SB_Log( "mm: RefreshServer req=%p server=%d", hRequest, iServer );
    }

    virtual int PingServer( uint32 unIP, uint16 usPort, void* pRequestServersResponse )
    {
        ServerQuery* query = NewServerQuery( ServerQuery::kPing, unIP, usPort, pRequestServersResponse );
        int id = query ? query->id : -1;
        SB_Log( "mm: PingServer %u.%u.%u.%u:%u handle=%d", ( unIP >> 24 ) & 0xFF, ( unIP >> 16 ) & 0xFF,
               ( unIP >> 8 ) & 0xFF, unIP & 0xFF, static_cast<unsigned>( usPort ), id );
        return id;
    }

    virtual int PlayerDetails( uint32 unIP, uint16 usPort, void* pRequestServersResponse )
    {
        ServerQuery* query = NewServerQuery( ServerQuery::kPlayers, unIP, usPort, pRequestServersResponse );
        int id = query ? query->id : -1;
        SB_Log( "mm: PlayerDetails %u.%u.%u.%u:%u handle=%d", ( unIP >> 24 ) & 0xFF, ( unIP >> 16 ) & 0xFF,
               ( unIP >> 8 ) & 0xFF, unIP & 0xFF, static_cast<unsigned>( usPort ), id );
        return id;
    }

    virtual int ServerRules( uint32 unIP, uint16 usPort, void* pRequestServersResponse )
    {
        ServerQuery* query = NewServerQuery( ServerQuery::kRules, unIP, usPort, pRequestServersResponse );
        int id = query ? query->id : -1;
        SB_Log( "mm: ServerRules %u.%u.%u.%u:%u handle=%d", ( unIP >> 24 ) & 0xFF, ( unIP >> 16 ) & 0xFF,
               ( unIP >> 8 ) & 0xFF, unIP & 0xFF, static_cast<unsigned>( usPort ), id );
        return id;
    }

    virtual void CancelServerQuery( int hServerQuery )
    {
        ReleaseServerQuery( FindServerQuery( hServerQuery ) );
    }

    virtual void* RequestAddressList( const char* const* addresses, const uint16* queryPorts, unsigned count,
                                    IServerListResponse* response )
    {
        if ( !addresses || !queryPorts || !count || count > 256 || !response || !g_matchmakingActive )
            return nullptr;
        auto request = std::make_shared<Request>();
        request->response = response;
        for ( unsigned i = 0; i < count; ++i )
            request->endpoints.push_back( { addresses[i], queryPorts[i] } );
        if ( !StartQuery( request ) )
            return nullptr;
        g_requests.push_back( request );
        return request.get();
    }

private:
    static Request* NewRequest( IServerListResponse* response, bool lanOnly )
    {
        if ( !response || !g_matchmakingActive )
            return nullptr;
        RequestPtr request( new ( std::nothrow ) Request() );
        if ( !request )
            return nullptr;
        request->response = response;
        request->lanOnly = lanOnly;
        request->thread = nullptr;
        request->refreshing = 1;
        request->cancelled = 0;
        request->published = 0;
        request->dispatched = 0;
        request->restartRequested = 0;
        g_requests.push_back( request );
        StartQuery( request );
        return request.get();
    }

    static Request* NewEmptyRequest( IServerListResponse* response )
    {
        if ( !response || !g_matchmakingActive )
            return nullptr;
        RequestPtr request( new ( std::nothrow ) Request() );
        if ( !request )
            return nullptr;
        request->response = response;
        request->lanOnly = true;
        request->thread = nullptr;
        request->refreshing = 0;
        request->cancelled = 0;
        request->published = 0;
        request->dispatched = 0;
        request->restartRequested = 0;
        g_requests.push_back( request );
        return request.get();
    }
};

CMatchmakingServers002 g_matchmakingServers002;

} // namespace

void* Offline_GetMatchmakingServers002()
{
    return &g_matchmakingServers002;
}

void Offline_MatchmakingInit()
{
    g_matchmakingActive = true;
}

void Offline_MatchmakingShutdown()
{
    g_matchmakingActive = false;
    std::vector<RequestPtr> requests = g_requests;
    requests.insert( requests.end(), g_retiredRequests.begin(), g_retiredRequests.end() );
    for ( const RequestPtr& request : requests )
    {
        InterlockedExchange( &request->cancelled, 1 );
        JoinAndClose( request->thread );
    }
    std::vector<ServerQueryPtr> queries = g_serverQueries;
    queries.insert( queries.end(), g_retiredServerQueries.begin(), g_retiredServerQueries.end() );
    for ( const ServerQueryPtr& query : queries )
    {
        InterlockedExchange( &query->cancelled, 1 );
        JoinAndClose( query->thread );
    }
    g_requests.clear();
    g_retiredRequests.clear();
    g_serverQueries.clear();
    g_retiredServerQueries.clear();
}

void Offline_MatchmakingPump()
{
    if ( !g_matchmakingActive )
        return;

    ReapRetiredQueries();
    const std::vector<RequestPtr> requests = g_requests;
    for ( const RequestPtr& request : requests )
    {
        if ( !FindRequest( request.get() ) )
            continue;
        if ( InterlockedCompareExchange( &request->restartRequested, 0, 0 )
             && !InterlockedCompareExchange( &request->refreshing, 0, 0 ) )
        {
            JoinAndClose( request->thread );
            EnterCriticalSection( &request->lock );
            request->servers.clear();
            request->serverKeys.clear();
            LeaveCriticalSection( &request->lock );
            InterlockedExchange( &request->restartRequested, 0 );
            StartQuery( request );
            continue;
        }
        if ( InterlockedCompareExchange( &request->cancelled, 0, 0 ) ||
             InterlockedCompareExchange( &request->published, 0, 0 ) )
            continue;

        const bool refreshing = InterlockedCompareExchange( &request->refreshing, 0, 0 ) != 0;
        EnterCriticalSection( &request->lock );
        const int serverCount = static_cast<int>( request->servers.size() );
        LeaveCriticalSection( &request->lock );
        IServerListResponse* response = request->response;
        // Publishing ~2400 rows in one frame froze the browser for hundreds
        // of milliseconds. Feed the list to the UI in small chunks instead.
        const int chunkEnd = request->dispatched + 32 > serverCount
            ? serverCount : request->dispatched + 32;
        bool dispatch = true;
        for ( int i = request->dispatched; i < chunkEnd; ++i )
        {
            if ( !g_matchmakingActive || !FindRequest( request.get() )
                 || InterlockedCompareExchange( &request->cancelled, 0, 0 ) )
            {
                dispatch = false;
                break;
            }
            response->ServerResponded( request.get(), i );
        }
        request->dispatched = dispatch ? chunkEnd : 0;
        if ( refreshing || !dispatch || request->dispatched < serverCount
             || !g_matchmakingActive || !FindRequest( request.get() )
             || InterlockedCompareExchange( &request->cancelled, 0, 0 )
             || InterlockedCompareExchange( &request->refreshing, 0, 0 ) )
            continue;

        InterlockedExchange( &request->published, 1 );
        int zeros = 0;
        for ( const auto& s : request->servers )
            if ( s.m_nPlayers == 0 )
                ++zeros;
        const char* source = !request->endpoints.empty() ? "addresses" : request->lanOnly ? "LAN" : "Internet";
        SB_Log( "mm: list %s complete count=%zu zeros=%d", source, request->servers.size(), zeros );
        response->RefreshComplete( request.get(), request->servers.empty() ? 1 : 0 );
    }

    const std::vector<ServerQueryPtr> queries = g_serverQueries;
    for ( const ServerQueryPtr& query : queries )
    {
        if ( !FindServerQuery( query->id ) || !InterlockedCompareExchange( &query->done, 0, 0 )
             || InterlockedCompareExchange( &query->cancelled, 0, 0 ) )
            continue;
        if ( InterlockedCompareExchange( &query->published, 1, 0 ) )
            continue;
        if ( query->kind == ServerQuery::kPing )
        {
            IPingResponse* response = static_cast<IPingResponse*>( query->response );
            SB_Log( "mm: ping done ok=%d players=%d ping=%d", query->ok ? 1 : 0, query->item.m_nPlayers, query->item.m_nPing );
            if ( query->ok )
                response->ServerResponded( query->item );
            else
                response->ServerFailedToRespond();
        }
        else if ( query->kind == ServerQuery::kPlayers )
        {
            IPlayersResponse* response = static_cast<IPlayersResponse*>( query->response );
            if ( query->ok )
            {
                for ( const PlayerEntry& player : query->players )
                {
                    if ( InterlockedCompareExchange( &query->cancelled, 0, 0 ) )
                        break;
                    response->AddPlayerToList( player.name.c_str(), player.score, player.time );
                }
                if ( !InterlockedCompareExchange( &query->cancelled, 0, 0 ) )
                    response->PlayersRefreshComplete();
            }
            else
            {
                response->PlayersFailedToRespond();
            }
        }
        else
        {
            IRulesResponse* response = static_cast<IRulesResponse*>( query->response );
            if ( query->ok )
            {
                for ( const RuleEntry& rule : query->rules )
                {
                    if ( InterlockedCompareExchange( &query->cancelled, 0, 0 ) )
                        break;
                    response->RulesResponded( rule.key.c_str(), rule.value.c_str() );
                }
                if ( !InterlockedCompareExchange( &query->cancelled, 0, 0 ) )
                    response->RulesRefreshComplete();
            }
            else
            {
                response->RulesFailedToRespond();
            }
        }
        ReleaseServerQuery( query );
    }
}
