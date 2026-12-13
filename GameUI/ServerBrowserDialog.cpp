#include "ServerBrowserDialog.h"
#include "ServerCountryFlags.h"
#include "GameUI_Interface.h"
#include "GameUIPalette.h"

#include "Button.h"
#include "CheckButton.h"
#include "ComboBox.h"
#include "FileSystem.h"
#include "ImageList.h"
#include "Menu.h"

#include "Label.h"
#include "PropertyPage.h"
#include "PropertySheet.h"
#include "ListPanel.h"
#include "TextEntry.h"
#include "wrect.h"
#include "cl_dll.h"
#include "vgui/ILocalize.h"
#include "vgui/IScheme.h"
#include "vgui/KeyValues.h"
#include "vgui_controls/Controls.h"

#include "../external/steamworks/steam_api_common.h"
#include "../external/steamworks/isteamfriends.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#ifdef GetClassName
#undef GetClassName   // Win32 macro
#endif
#ifdef CreateFont
#undef CreateFont
#endif
#include <cstring>
#include <cwchar>

#ifdef PropertySheet
#undef PropertySheet // Windows macro hides vgui2::PropertySheet
#endif
#include <string>
#include <vector>

#ifndef _WIN32
#include <strings.h>
#define stricmp strcasecmp
#endif

namespace
{
enum ServerColumn { Country, Password, Bots, Name, Mode, Players, Map, Ping, Friends };
constexpr char kCommunityMatchmaking[] = "CS16CommunityMatchmakingServers001";

int BrowserPixels( int pixels )
{
	int wide, tall;
	vgui2::surface()->GetScreenSize( wide, tall );
	const int scale = ( std::clamp )( ( std::min )( tall, wide * 720 / 1000 ), 540, 1260 );
	return ( pixels * scale + 360 ) / 720;
}

std::wstring ReadDisplayText( const char* input );

using GameUIPalette::kBackground;
using GameUIPalette::kControlBackground;
using GameUIPalette::kFieldBackground;
using GameUIPalette::kHoverBackground;
using GameUIPalette::kListBackground;
const Color kText( 230, 234, 222, 255 );
const Color kMutedText( 187, 198, 178, 255 );
const Color kAccent( 234, 215, 134, 255 );

enum class BrowserFont { Body, Heading, Title };

vgui2::HFont GetBrowserFont( vgui2::IScheme* scheme, BrowserFont style = BrowserFont::Body )
{
	static vgui2::HFont fonts[3][32] = {};
	const int height = ( std::max )( 12, BrowserPixels( style == BrowserFont::Title ? 16 : 14 ) );
	auto& font = fonts[static_cast<int>( style )][height];
	if ( !font )
	{
		auto* surface = vgui2::surface();
		const auto handle = surface->CreateFont();
		const int weight = style == BrowserFont::Body ? 500 : 700;
		font = surface->AddGlyphSetToFont( handle, "Tahoma", height, weight, 0, 0,
			vgui2::ISurface::FONTFLAG_ANTIALIAS, 0, 0 ) ? handle : scheme->GetFontEx( "Default", false, false );
	}
	return font;
}

class CServerLabel : public vgui2::Label
{
	DECLARE_CLASS_SIMPLE( CServerLabel, vgui2::Label );
public:
	using BaseClass::BaseClass;

	void ApplySchemeSettings( vgui2::IScheme* scheme ) override
	{
		BaseClass::ApplySchemeSettings( scheme );
		SetFont( GetBrowserFont( scheme ) );
		SetFgColor( kText );
		SetPaintBackgroundEnabled( false );
	}
};

class CServerCheckButton : public vgui2::CheckButton
{
	DECLARE_CLASS_SIMPLE( CServerCheckButton, vgui2::CheckButton );
public:
	using BaseClass::BaseClass;

	void ApplySchemeSettings( vgui2::IScheme* scheme ) override
	{
		BaseClass::ApplySchemeSettings( scheme );
		SetFont( GetBrowserFont( scheme ) );
		SetDefaultColor( kText, kBackground );
		SetArmedColor( kAccent, kBackground );
		SetDepressedColor( kText, kBackground );
	}
};

void StyleBrowserMenu( vgui2::Menu* menu, vgui2::IScheme* scheme )
{
	menu->SetFont( GetBrowserFont( scheme ) );
	menu->SetMenuItemHeight( BrowserPixels( 22 ) );
}

void StyleBrowserButton( vgui2::Button* button )
{
	button->SetDefaultColor( kText, kControlBackground );
	button->SetArmedColor( kAccent, kHoverBackground );
	button->SetDepressedColor( kText, kFieldBackground );
}

class CServerButton : public vgui2::Button
{
	DECLARE_CLASS_SIMPLE( CServerButton, vgui2::Button );
public:
	using BaseClass::BaseClass;

	void ApplySchemeSettings( vgui2::IScheme* scheme ) override
	{
		BaseClass::ApplySchemeSettings( scheme );
		SetFont( GetBrowserFont( scheme ) );
		StyleBrowserButton( this );
		SetDisabledFgColor1( Color( 64, 73, 57, 255 ) );
		SetDisabledFgColor2( Color( 154, 164, 144, 255 ) );
	}
};

bool IsRussian()
{
	return !stricmp( vgui2::surface()->GetLanguage(), "russian" );
}

const wchar_t* LocalText( const wchar_t* english, const wchar_t* russian )
{
	return IsRussian() ? russian : english;
}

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

struct MatchMakingKeyValuePair_t
{
	char m_szKey[64];
	char m_szValue[64];
};

struct IServerListResponse
{
	virtual void ServerResponded( void* request, int server ) = 0;
	virtual void ServerFailedToRespond( void* request, int server ) = 0;
	virtual void RefreshComplete( void* request, int response ) = 0;
};

struct IPingResponse
{
	virtual void ServerResponded( GServerItem& server ) = 0;
	virtual void ServerFailedToRespond() = 0;
};

struct IPlayersResponse
{
	virtual void AddPlayerToList( const char* name, int score, float timePlayed ) = 0;
	virtual void PlayersFailedToRespond() = 0;
	virtual void PlayersRefreshComplete() = 0;
};

struct IRulesResponse
{
	virtual void RulesResponded( const char* rule, const char* value ) = 0;
	virtual void RulesFailedToRespond() = 0;
	virtual void RulesRefreshComplete() = 0;
};

class CServerTabButton : public CServerButton
{
	DECLARE_CLASS_SIMPLE( CServerTabButton, CServerButton );
public:
	CServerTabButton( vgui2::Panel* parent, const char* name, const char* text )
		: BaseClass( parent, name, text ), m_active( false )
	{
		SetContentAlignment( vgui2::Label::a_center );
	}

	void SetActive( bool active )
	{
		m_active = active;
		InvalidateLayout( false, false );
		UpdateColors();
	}

	void ApplySchemeSettings( vgui2::IScheme* scheme ) override
	{
		BaseClass::ApplySchemeSettings( scheme );
		SetFont( GetBrowserFont( scheme ) );
		UpdateColors();
	}

protected:
	Color GetButtonBgColor() override
	{
		return m_active ? GetParent()->GetBgColor() : BaseClass::GetButtonBgColor();
	}

	void PaintBorder() override
	{
		BaseClass::PaintBorder();
		if ( m_active )
		{
			auto* surface = vgui2::surface();
			surface->DrawSetColor( GetButtonBgColor() );
			surface->DrawFilledRect( 1, GetTall() - 2, GetWide() - 1, GetTall() );
		}
	}

	vgui2::IBorder* GetBorder( bool, bool, bool, bool ) override
	{
		return vgui2::scheme()->GetIScheme( GetScheme() )->GetBorder( "TabBorder" );
	}

private:
	void UpdateColors()
	{
		const Color text = m_active ? kAccent : kText;
		SetDefaultColor( text, kControlBackground );
		SetArmedColor( kAccent, kHoverBackground );
		SetDepressedColor( text, kFieldBackground );
		Repaint();
	}

	bool m_active;
};

class CServerListPanel : public vgui2::ListPanel
{
	DECLARE_CLASS_SIMPLE( CServerListPanel, vgui2::ListPanel );
public:
	using BaseClass::BaseClass;

	void ApplySchemeSettings( vgui2::IScheme* scheme ) override
	{
		BaseClass::ApplySchemeSettings( scheme );
		const auto bodyFont = GetBrowserFont( scheme );
		SetFont( bodyFont );
		SetEmptyListTextStyle( bodyFont, kMutedText );
		SetColumnHeaderHeight( BrowserPixels( 18 ) );
		for ( int index = 0; index < GetChildCount(); ++index )
		{
			if ( auto* header = dynamic_cast<vgui2::Button*>( GetChild( index ) ) )
			{
				header->SetFont( bodyFont );
				StyleBrowserButton( header );
			}
		}
	}
};

class CServerComboBox : public vgui2::ComboBox
{
	DECLARE_CLASS_SIMPLE( CServerComboBox, vgui2::ComboBox );
public:
	explicit CServerComboBox( vgui2::Panel* parent, int lines ) : BaseClass( parent, nullptr, lines, false ) {}

	void ApplySchemeSettings( vgui2::IScheme* scheme ) override
	{
		BaseClass::ApplySchemeSettings( scheme );
		SetBorder( scheme->GetBorder( "ButtonDepressedBorder" ) );
		SetFgColor( kText );
		SetFont( GetBrowserFont( scheme ) );
		StyleBrowserMenu( GetMenu(), scheme );
	}
};

class CServerTextEntry : public vgui2::TextEntry
{
	DECLARE_CLASS_SIMPLE( CServerTextEntry, vgui2::TextEntry );
public:
	using BaseClass::BaseClass;

	void ApplySchemeSettings( vgui2::IScheme* scheme ) override
	{
		BaseClass::ApplySchemeSettings( scheme );
		SetBorder( scheme->GetBorder( "ButtonDepressedBorder" ) );
		SetFgColor( kText );
		SetFont( GetBrowserFont( scheme ) );
	}
};

class CServerFilterSurface : public vgui2::Panel
{
	DECLARE_CLASS_SIMPLE( CServerFilterSurface, vgui2::Panel );
public:
	using BaseClass::BaseClass;

	void PaintBackground() override
	{
		auto* surface = vgui2::surface();
		surface->DrawSetColor( kControlBackground );
		surface->DrawFilledRect( 0, 0, GetWide(), GetTall() );
		surface->DrawSetColor( 109, 121, 100, 255 );
		surface->DrawFilledRect( 0, 0, GetWide(), 1 );
	}
};

class CServerSettingsButton : public CServerButton
{
	DECLARE_CLASS_SIMPLE( CServerSettingsButton, CServerButton );
public:
	explicit CServerSettingsButton( vgui2::Panel* parent )
		: BaseClass( parent, "ServerListSettings", "" ) {}

	void Paint() override
	{
		BaseClass::Paint();
		constexpr int iconSize = 18;
		auto* surface = vgui2::surface();
		if ( !m_icon || !surface->IsTextureIDValid( m_icon ) )
		{
			// Write the coverage of the teeth and the central hole to the alpha channel.
			unsigned char rgba[iconSize * iconSize * 4] = {};
			for ( int y = 0; y < iconSize; ++y )
			{
				for ( int x = 0; x < iconSize; ++x )
				{
					const float dx = x + 0.5f - iconSize / 2.0f;
					const float dy = y + 0.5f - iconSize / 2.0f;
					const float distance = std::sqrt( dx * dx + dy * dy );
					const float tooth = std::cos( 8.0f * std::atan2( dy, dx ) );
					const float radius = 6.1f + 1.9f * ( std::clamp )( 3.0f * tooth, 0.0f, 1.0f );
					const float edge = ( std::min )( radius - distance, distance - 2.8f );
					auto* pixel = &rgba[( y * iconSize + x ) * 4];
					pixel[0] = pixel[1] = pixel[2] = 255;
					pixel[3] = static_cast<unsigned char>( 255.0f * ( std::clamp )( edge + 0.5f, 0.0f, 1.0f ) );
				}
			}
			m_icon = surface->CreateNewTextureID( true );
			surface->DrawSetTextureRGBA( m_icon, rgba, iconSize, iconSize, true, false );
		}
		const int drawSize = BrowserPixels( 12 );
		const int x = ( GetWide() - drawSize ) / 2;
		const int y = ( GetTall() - drawSize ) / 2;
		surface->DrawSetColor( GetButtonFgColor() );
		surface->DrawSetTexture( m_icon );
		surface->DrawTexturedRect( x, y, x + drawSize, y + drawSize );
	}

private:
	int m_icon = 0;
};

class CServerInfoDialog : public vgui2::Frame
{
	DECLARE_CLASS_SIMPLE( CServerInfoDialog, vgui2::Frame );

public:
	CServerInfoDialog( vgui2::Panel* parent, const char* address )
		: BaseClass( parent, "ServerInfoDialog", false, false )
	{
		snprintf( m_address, sizeof( m_address ), "%s", address );
		SetTitle( "#ServerBrowser_GameInfoTitle", true );
		SetSize( BrowserPixels( 575 ), BrowserPixels( 460 ) );
		SetMinimumSize( BrowserPixels( 400 ), BrowserPixels( 290 ) );
		SetSizeable( true );
		SetDeleteSelfOnClose( false );
		MakePopup( true, false );
		MoveToCenterOfScreen();

		m_pServerName = new CServerLabel( this, "ServerName", "" );
		m_pSummary = new CServerLabel( this, "Summary", "" );
		m_pSheet = new vgui2::PropertySheet( this, "InfoSheet" );
		m_pSheet->SetPaintBackgroundEnabled( false );
		m_pSheet->AddActionSignalTarget( this );
		vgui2::PropertyPage* playersPage = new vgui2::PropertyPage( m_pSheet, "PlayersPage", false );
		vgui2::PropertyPage* rulesPage = new vgui2::PropertyPage( m_pSheet, "RulesPage", false );
		for ( auto* page : { playersPage, rulesPage } )
		{
			page->SetPaintBackgroundEnabled( false );
			page->SetPaintBorderEnabled( false );
		}
		m_pSheet->AddPage( playersPage, "#ServerBrowser_Players" );
		m_pSheet->AddPage( rulesPage, "#ServerBrowser_Game" );

		m_pPlayers = new CServerListPanel( playersPage, "PlayersList" );
		m_pPlayers->AddColumnHeader( 0, "Name", "#ServerBrowser_PlayerName", BrowserPixels( 360 ), vgui2::ListPanel::COLUMN_RESIZEWITHWINDOW );
		m_pPlayers->AddColumnHeader( 1, "Score", "#ServerBrowser_Score", BrowserPixels( 66 ), 0 );
		m_pPlayers->AddColumnHeader( 2, "Time", "#ServerBrowser_Time", BrowserPixels( 100 ), 0 );

		m_pRules = new CServerListPanel( rulesPage, "RulesList" );
		m_pRules->AddColumnHeader( 0, "Name", "Setting", BrowserPixels( 175 ), 0 );
		m_pRules->AddColumnHeader( 1, "Value", "Value", BrowserPixels( 350 ), vgui2::ListPanel::COLUMN_RESIZEWITHWINDOW );
		if ( IsRussian() )
		{
			m_pRules->SetColumnHeaderText( 0, const_cast<wchar_t*>( L"\u041f\u0430\u0440\u0430\u043c\u0435\u0442\u0440" ) );
			m_pRules->SetColumnHeaderText( 1, const_cast<wchar_t*>( L"\u0417\u043d\u0430\u0447\u0435\u043d\u0438\u0435" ) );
		}
		m_pPlayers->SetEmptyListText( "#ServerBrowser_RefreshingServerList" );
		m_pRules->SetEmptyListText( "#ServerBrowser_RefreshingServerList" );

		m_pConnect = new CServerButton( this, "Connect", "#ServerBrowser_Connect" );
		m_pConnect->SetCommand( "Connect" );
		m_pConnect->AddActionSignalTarget( this );
		m_pClose = new CServerButton( this, "Close", "#ServerBrowser_Close" );
		m_pClose->SetCommand( "Close" );
		m_pClose->AddActionSignalTarget( this );
		for ( auto* button : { m_pConnect, m_pClose } )
			button->SetContentAlignment( vgui2::Label::a_center );
	}

	void SetSummary( const std::wstring& name, const char* map, int players, int maxPlayers, int ping )
	{
		const auto address = ReadDisplayText( m_address );
		m_pServerName->SetText( name.empty() ? address.c_str() : name.c_str() );
		wchar_t text[256];
		if ( players >= 0 && maxPlayers >= 0 && ping >= 0 )
			swprintf( text, sizeof( text ) / sizeof( text[0] ),
				LocalText( L"Map: %ls   \u2022   Players: %d/%d   \u2022   Ping: %d ms",
					L"\u041a\u0430\u0440\u0442\u0430: %ls   \u2022   \u0418\u0433\u0440\u043e\u043a\u0438: %d/%d   \u2022   \u041f\u0438\u043d\u0433: %d \u043c\u0441" ),
				ReadDisplayText( map ).c_str(), players, maxPlayers, ping );
		else
			swprintf( text, sizeof( text ) / sizeof( text[0] ), L"%ls", address.c_str() );
		m_pSummary->SetText( text );
	}

	void AddPlayer( const char* name, int score, float timePlayed )
	{
		char timeText[32];
		if ( std::isfinite( timePlayed ) && timePlayed >= 0 && timePlayed < 3600000.0f )
		{
			const int seconds = static_cast<int>( timePlayed );
			snprintf( timeText, sizeof( timeText ), "%02d:%02d:%02d", seconds / 3600, seconds / 60 % 60, seconds % 60 );
		}
		else
			snprintf( timeText, sizeof( timeText ), "-" );
		char scoreText[16];
		snprintf( scoreText, sizeof( scoreText ), "%d", score );
		KeyValues* item = new KeyValues( "Player" );
		const auto playerName = ReadDisplayText( name );
		item->SetWString( "Name", playerName.empty() ? L"\u2014" : playerName.c_str() );
		item->SetString( "Score", scoreText );
		item->SetString( "Time", timeText );
		m_pPlayers->AddItem( item, 0, false, false );
		item->deleteThis();
	}

	void AddRule( const char* rule, const char* value )
	{
		KeyValues* item = new KeyValues( "Rule" );
		item->SetWString( "Name", ReadDisplayText( rule ).c_str() );
		item->SetWString( "Value", ReadDisplayText( value ).c_str() );
		m_pRules->AddItem( item, 0, false, false );
		item->deleteThis();
	}

	void SetPlayerQueryStatus( const char* text )
	{
		m_pPlayers->SetEmptyListText( text );
	}

	void SetRuleQueryStatus( const char* text )
	{
		m_pRules->SetEmptyListText( text );
	}

protected:
	void ApplySchemeSettings( vgui2::IScheme* scheme ) override
	{
		BaseClass::ApplySchemeSettings( scheme );
		SetTitleFont( GetBrowserFont( scheme, BrowserFont::Title ) );
		const auto tabFont = GetBrowserFont( scheme, BrowserFont::Heading );
		m_pServerName->SetFont( GetBrowserFont( scheme, BrowserFont::Title ) );
		for ( int index = 0; index < m_pSheet->GetChildCount(); ++index )
		{
			if ( auto* tab = dynamic_cast<vgui2::Button*>( m_pSheet->GetChild( index ) ) )
			{
				tab->SetFont( tabFont );
				tab->SetContentAlignment( vgui2::Label::a_center );
				StyleBrowserButton( tab );
			}
		}
	}

	MESSAGE_FUNC( OnPageChanged, "PageChanged" )
	{
		InvalidateLayout( false, false );
	}

	void PerformLayout() override
	{
		BaseClass::PerformLayout();
		const int margin = BrowserPixels( 12 );
		const int h = BrowserPixels( 26 );
		const int w = GetWide(), t = GetTall();
		m_pServerName->SetBounds( margin, BrowserPixels( 32 ), w - 2 * margin, h );
		m_pSummary->SetBounds( margin, BrowserPixels( 57 ), w - 2 * margin, h );
		const int sheetY = BrowserPixels( 87 );
		m_pSheet->SetBounds( margin, sheetY, w - 2 * margin, t - sheetY - h - 2 * margin );
		m_pSheet->InvalidateLayout( true, false );
		for ( auto* list : { m_pPlayers, m_pRules } )
			list->SetBounds( 0, 0, list->GetParent()->GetWide(), list->GetParent()->GetTall() );
		m_pConnect->SetBounds( w - margin - BrowserPixels( 208 ), t - margin - h, BrowserPixels( 120 ), h );
		m_pClose->SetBounds( w - margin - BrowserPixels( 80 ), t - margin - h, BrowserPixels( 80 ), h );
	}

	void OnCommand( const char* command ) override
	{
		if ( !stricmp( command, "Connect" ) )
		{
			static_cast<CServerBrowserDialog*>( GetParent() )->ConnectAddress( m_address );
		}
		else if ( !stricmp( command, "Close" ) )
			Close();
		else
			BaseClass::OnCommand( command );
	}

private:
	vgui2::Label* m_pServerName;
	vgui2::Label* m_pSummary;
	vgui2::PropertySheet* m_pSheet;
	vgui2::ListPanel* m_pPlayers;
	vgui2::ListPanel* m_pRules;
	vgui2::Button* m_pConnect;
	vgui2::Button* m_pClose;
	char m_address[128];
};

static CServerInfoDialog* s_infoDialog = nullptr;

class CPlayersResponseImpl : public IPlayersResponse
{
public:
	CServerBrowserDialog* dialog = nullptr;
	CServerInfoDialog* info = nullptr;

	void AddPlayerToList( const char* name, int score, float timePlayed ) override
	{
		if ( info )
			info->AddPlayer( name, score, timePlayed );
	}
	void PlayersFailedToRespond() override
	{
		if ( dialog ) dialog->OnPlayersComplete( false );
	}
	void PlayersRefreshComplete() override
	{
		if ( dialog ) dialog->OnPlayersComplete( true );
	}
};

class CPingResponseImpl : public IPingResponse
{
public:
	CServerBrowserDialog* dialog = nullptr;
	void ServerResponded( GServerItem& server ) override
	{
		if ( dialog )
			dialog->ApplyServerInfo( server.m_szServerName, server.m_szMap,
				server.m_nPlayers, server.m_nMaxPlayers, server.m_nPing );
	}
	void ServerFailedToRespond() override
	{
		if ( dialog ) dialog->OnPingFailed();
	}
};

class CRulesResponseImpl : public IRulesResponse
{
public:
	CServerInfoDialog* info = nullptr;
	CServerBrowserDialog* dialog = nullptr;
	void RulesResponded( const char* rule, const char* value ) override
	{
		if ( info ) info->AddRule( rule, value );
	}
	void RulesFailedToRespond() override
	{
		if ( dialog ) dialog->OnRulesComplete( false );
	}
	void RulesRefreshComplete() override
	{
		if ( dialog ) dialog->OnRulesComplete( true );
	}
};

static CPlayersResponseImpl s_playersResponse;
static CPingResponseImpl s_pingResponse;
static CRulesResponseImpl s_rulesResponse;

class ISteamMatchmakingServers002
{
public:
	virtual void* RequestInternetServerList( AppId_t app, MatchMakingKeyValuePair_t** filters,
		uint32 filterCount, IServerListResponse* response ) = 0;
	virtual void* RequestLANServerList( AppId_t app, IServerListResponse* response ) = 0;
	virtual void* RequestFriendsServerList( AppId_t app, MatchMakingKeyValuePair_t** filters,
		uint32 filterCount, IServerListResponse* response ) = 0;
	virtual void* RequestFavoritesServerList( AppId_t app, MatchMakingKeyValuePair_t** filters,
		uint32 filterCount, IServerListResponse* response ) = 0;
	virtual void* RequestHistoryServerList( AppId_t app, MatchMakingKeyValuePair_t** filters,
		uint32 filterCount, IServerListResponse* response ) = 0;
	virtual void* RequestSpectatorServerList( AppId_t app, MatchMakingKeyValuePair_t** filters,
		uint32 filterCount, IServerListResponse* response ) = 0;
	virtual void ReleaseRequest( void* request ) = 0;
	virtual GServerItem* GetServerDetails( void* request, int server ) = 0;
	virtual void CancelQuery( void* request ) = 0;
	virtual void RefreshQuery( void* request ) = 0;
	virtual bool IsRefreshing( void* request ) = 0;
	virtual int GetServerCount( void* request ) = 0;
	virtual void RefreshServer( void* request, int server ) = 0;
	virtual int PingServer( uint32 ip, uint16 port, void* response ) = 0;
	virtual int PlayerDetails( uint32 ip, uint16 port, void* response ) = 0;
	virtual int ServerRules( uint32 ip, uint16 port, void* response ) = 0;
	virtual void CancelServerQuery( int query ) = 0;
	virtual void* RequestAddressList( const char* const* addresses, const uint16* queryPorts, unsigned count,
		IServerListResponse* response ) = 0;
};

void FormatAddress( unsigned int ip, char* output, int outputSize )
{
	snprintf( output, outputSize, "%u.%u.%u.%u",
		( ip >> 24 ) & 0xFF, ( ip >> 16 ) & 0xFF, ( ip >> 8 ) & 0xFF, ip & 0xFF );
}

void CleanDisplayText( const char* input, char* output, int outputSize )
{
	if ( outputSize <= 0 )
		return;

	int index = 0;
	for ( ; input && input[index] && index < outputSize - 1; ++index )
	{
		unsigned char value = static_cast<unsigned char>( input[index] );
		output[index] = value < 32 ? ' ' : static_cast<char>( value );
	}
	output[index] = '\0';
}

std::wstring ReadDisplayText( const char* input )
{
	if ( !input )
		return {};
	wchar_t text[1024];
	const int capacity = static_cast<int>( sizeof( text ) / sizeof( text[0] ) );
	if ( !MultiByteToWideChar( CP_UTF8, MB_ERR_INVALID_CHARS, input, -1, text, capacity ) &&
		!MultiByteToWideChar( IsRussian() ? 1251 : CP_ACP, 0, input, -1, text, capacity ) )
		return {};
	std::wstring result;
	for ( const wchar_t* p = text; *p; ++p )
	{
		wchar_t c = *p;
		if ( ( c >= 0x202A && c <= 0x202E ) || ( c >= 0x2066 && c <= 0x2069 ) ||
			( c >= 0xD800 && c <= 0xF8FF ) || ( c >= 0x2580 && c <= 0x259F ) || c == 0xFE0F || c == 0xFEFF || c == 0xFFFD )
			continue;
		if ( c < L' ' || c == 0x7F )
			c = L' ';
		if ( c != L' ' || ( !result.empty() && result.back() != L' ' ) )
			result += c;
	}
	if ( !result.empty() && result.back() == L' ' )
		result.pop_back();
	return result;
}

bool IsRegionalCountry( const char* country )
{
	for ( const char* member : { "RU", "AM", "AZ", "BY", "KZ", "KG", "MD", "TJ", "TM", "UZ" } )
	{
		if ( !strcmp( member, country ) )
			return true;
	}
	return false;
}

static bool ContainsNoCase( const char* haystack, const char* needle )
{
	if ( !haystack || !needle || !needle[0] )
		return true;
	const size_t needleLength = strlen( needle );
	const size_t haystackLength = strlen( haystack );
	if ( needleLength > haystackLength )
		return false;
	for ( size_t i = 0; i + needleLength <= haystackLength; ++i )
		if ( !_strnicmp( haystack + i, needle, needleLength ) )
			return true;
	return false;
}

const char* GetServerMode( const char* tags, const char* name, const char* map )
{
	const struct { const char* keyword; const char* title; } modes[] = {
		{ "zombie", "ZombieMod" }, { "zm_", "ZombieMod" }, { "ze_", "ZombieMod" },
		{ "deathmatch", "DeathMatch" }, { "csdm", "DeathMatch" },
		{ "deathrun", "Deathrun" }, { "surf", "Surf" }, { "classic", "Classic" }
	};
	for ( const auto& mode : modes )
		if ( ContainsNoCase( tags, mode.keyword ) || ContainsNoCase( name, mode.keyword )
			|| ContainsNoCase( map, mode.keyword ) )
			return mode.title;
	return "Public";
}

bool NormalizeAddress( const char* text, char* address, size_t size )
{
	if ( !text || !text[0] )
		return false;

	const char* portText = strchr( text, ':' );
	const size_t hostLength = portText ? portText - text : strlen( text );
	if ( hostLength == 0 || hostLength > 63 )
		return false;
	bool numeric = true;
	for ( size_t i = 0; i < hostLength; ++i )
	{
		const char c = text[i];
		if ( ( c >= '0' && c <= '9' ) || c == '.' )
			continue;
		if ( !( c >= 'a' && c <= 'z' ) && !( c >= 'A' && c <= 'Z' ) && c != '-' )
			return false;
		numeric = false;
	}

	unsigned port = 27015;
	if ( portText )
	{
		port = 0;
		for ( const char* p = portText + 1; *p; ++p )
		{
			if ( *p < '0' || *p > '9' )
				return false;
			port = 10 * port + ( *p - '0' );
			if ( port > 65535 )
				return false;
		}
		if ( port == 0 )
			return false;
	}
	if ( numeric )
	{
		unsigned a, b, c, d;
		char extra;
		char host[64];
		snprintf( host, sizeof( host ), "%.*s", static_cast<int>( hostLength ), text );
		if ( sscanf( host, "%3u.%3u.%3u.%3u%c", &a, &b, &c, &d, &extra ) != 4
			|| a > 255 || b > 255 || c > 255 || d > 255 )
			return false;
		const int length = snprintf( address, size, "%u.%u.%u.%u:%u", a, b, c, d, port );
		return length > 0 && static_cast<size_t>( length ) < size;
	}
	const int length = snprintf( address, size, "%.*s:%u", static_cast<int>( hostLength ), text, port );
	return length > 0 && static_cast<size_t>( length ) < size;
}

bool ReadIPv4Address( const char* address, unsigned& ip, unsigned& port )
{
	unsigned a, b, c, d;
	char trailing;
	if ( sscanf( address, "%u.%u.%u.%u:%u%c", &a, &b, &c, &d, &port, &trailing ) != 5
		|| a > 255 || b > 255 || c > 255 || d > 255 || port == 0 || port > 65535 )
		return false;
	ip = ( a << 24 ) | ( b << 16 ) | ( c << 8 ) | d;
	return true;
}

int CompareNumbers( int first, int second )
{
	return ( first > second ) - ( first < second );
}

int SortByPlayers( vgui2::ListPanel*, const vgui2::ListPanelItem& first, const vgui2::ListPanelItem& second )
{
	return CompareNumbers( first.kv->GetInt( "PlayerCount" ), second.kv->GetInt( "PlayerCount" ) );
}

int SortByPing( vgui2::ListPanel*, const vgui2::ListPanelItem& first, const vgui2::ListPanelItem& second )
{
	const int a = first.kv->GetInt( "PingValue" );
	const int b = second.kv->GetInt( "PingValue" );
	return CompareNumbers( a < 0 ? 65536 : a, b < 0 ? 65536 : b );
}

}

class CServerListResponse : public IServerListResponse
{
public:
	explicit CServerListResponse( CServerBrowserDialog* dialog )
		: m_pDialog( dialog )
	{
	}

	void ServerResponded( void* request, int server ) override
	{
		if ( m_pDialog )
			m_pDialog->ServerResponded( request, server );
	}

	void ServerFailedToRespond( void* request, int server ) override
	{
		(void)request;
		(void)server;
	}

	void RefreshComplete( void* request, int response ) override
	{
		if ( m_pDialog )
			m_pDialog->RefreshComplete( request, response );
	}

private:
	CServerBrowserDialog* m_pDialog;
};

CServerBrowserDialog::CServerBrowserDialog( vgui2::Panel* parent )
	: BaseClass( parent, "ServerBrowserDialog", true, false )
	, m_pMatchmaking( nullptr )
	, m_request( nullptr )
	, m_pResponse( nullptr )
	, m_pInternet( nullptr )
	, m_pFavoritesTab( nullptr )
	, m_pHistoryTab( nullptr )
	, m_pLAN( nullptr )
	, m_pFriendsTab( nullptr )
	, m_pRefresh( nullptr )
	, m_pStop( nullptr )
	, m_pConnect( nullptr )
	, m_pAddServer( nullptr )
	, m_pFilters( nullptr )
	, m_pSettings( nullptr )
	, m_pFilterNotFull( nullptr )
	, m_pFilterHasPlayers( nullptr )
	, m_pFilterNoPassword( nullptr )
	, m_pPingFilter( nullptr )
	, m_pRegionFilter( nullptr )
	, m_pMapFilter( nullptr )
	, m_pMapLabel( nullptr )
	, m_pPingLabel( nullptr )
	, m_pRegionLabel( nullptr )
	, m_pFilterSummary( nullptr )
	, m_pAddressLabel( nullptr )
	, m_pStatus( nullptr )
	, m_pAddress( nullptr )
	, m_pListPage( nullptr )
	, m_pServerList( nullptr )
	, m_pContextMenu( nullptr )
	, m_pSettingsMenu( nullptr )
{
	// The browser lays out its columns and controls in pixels.
	SetHDProportional( HD_PROPORTIONAL_FORCE_DISABLED );
	SetProportional( false );
	int workspaceX, workspaceY, workspaceWide, workspaceTall;
	vgui2::surface()->GetWorkspaceBounds( workspaceX, workspaceY, workspaceWide, workspaceTall );
	int dialogWide = BrowserPixels( 866 );
	int dialogTall = BrowserPixels( 650 );
	const int maxWide = workspaceWide - 32;
	const int maxTall = workspaceTall - 32;
	if ( dialogWide > maxWide )
		dialogWide = maxWide;
	if ( dialogTall > maxTall )
		dialogTall = maxTall;
	SetMinimumSize( ( std::min )( BrowserPixels( 680 ), maxWide ), BrowserPixels( 330 ) );
	SetSize( dialogWide, dialogTall );
	SetSizeable( true );
	SetDeleteSelfOnClose( false );
	MakePopup( true, false );
	SetMenuButtonVisible( true );
	vgui2::localize()->AddFile( vgui2::filesystem(), "servers/serverbrowser_%language%.txt" );
	SetTitle( "#ServerBrowser_Servers", true );

	m_pInternet = new CServerTabButton( this, "TabInternet", "#ServerBrowser_InternetTab" );
	m_pFavoritesTab = new CServerTabButton( this, "TabFavorites", "#ServerBrowser_FavoritesTab" );
	m_pHistoryTab = new CServerTabButton( this, "TabHistory", "#ServerBrowser_HistoryTab" );
	m_pLAN = new CServerTabButton( this, "TabLAN", "#ServerBrowser_LanTab" );
	m_pFriendsTab = new CServerTabButton( this, "TabFriends", "#ServerBrowser_FriendsTab" );
	vgui2::Button* tabs[] = { m_pInternet, m_pFavoritesTab, m_pHistoryTab, m_pLAN, m_pFriendsTab };
	const char* tabCommands[] = { "TabInternet", "TabFavorites", "TabHistory", "TabLAN", "TabFriends" };
	for ( int i = 0; i < 5; ++i )
	{
		tabs[i]->SetCommand( tabCommands[i] );
		tabs[i]->AddActionSignalTarget( this );
	}
	static_cast<CServerTabButton*>( m_pInternet )->SetActive( true );

	m_pRefresh = new CServerButton( this, "Refresh", "#ServerBrowser_Refresh" );
	m_pRefresh->SetCommand( "Refresh" );
	m_pRefresh->AddActionSignalTarget( this );
	m_pStop = new CServerButton( this, "Stop", LocalText( L"Stop", L"\u041e\u0441\u0442\u0430\u043d\u043e\u0432\u0438\u0442\u044c" ) );
	m_pStop->SetCommand( "StopRefresh" );
	m_pStop->AddActionSignalTarget( this );
	m_pStop->SetEnabled( false );
	m_pConnect = new CServerButton( this, "Connect", "#ServerBrowser_Connect" );
	m_pConnect->SetCommand( "Connect" );
	m_pConnect->AddActionSignalTarget( this );
	m_pConnect->SetEnabled( false );
	m_pFilterSurface = new CServerFilterSurface( this, "FilterSurface" );
	m_pFilterSurface->SetZPos( -1 );
	m_pFilterSurface->SetMouseInputEnabled( false );
	m_pFilterSurface->SetKeyBoardInputEnabled( false );
	m_pFilters = new CServerButton( this, "Filters", "#ServerBrowser_Filter" );
	m_pFilters->SetCommand( "Filters" );
	m_pFilters->AddActionSignalTarget( this );

	m_pAddressLabel = new CServerLabel( this, "AddressLabel", "#ServerBrowser_IPAddressLabel" );
	m_pAddress = new CServerTextEntry( this, "Address" );
	m_pAddress->SetText( "" );
	m_pAddress->SetMaximumCharCount( 69 );
	m_pAddress->AddActionSignalTarget( this );
	m_pAddServer = new CServerButton( this, "AddServer", "#ServerBrowser_AddServer" );
	m_pAddServer->SetCommand( "AddServer" );
	m_pAddServer->AddActionSignalTarget( this );
	m_pAddressLabel->SetVisible( false );
	m_pAddress->SetVisible( false );
	m_pAddServer->SetVisible( false );
	LoadServerLists();
	m_pSettings = new CServerSettingsButton( this );
	m_pSettings->SetCommand( "ServerListSettings" );
	m_pSettings->AddActionSignalTarget( this );
	for ( auto* button : { m_pFilters, m_pRefresh, m_pStop, m_pConnect, m_pSettings, m_pAddServer } )
		button->SetContentAlignment( vgui2::Label::a_center );
	m_pStatus = new CServerLabel( this, "Status", "" );
	m_pFilterSummary = new CServerLabel( this, "FilterSummary", "" );

	m_pListPage = new vgui2::PropertyPage( this, "ServerListPage", true );
	m_pListPage->SetPaintBackgroundEnabled( false );
	m_pListPage->SetMouseInputEnabled( false );
	m_pListPage->SetKeyBoardInputEnabled( false );
	m_pServerList = new CServerListPanel( this, "ServerList" );
	m_pServerList->SetPaintBorderEnabled( false );
	m_pServerList->SetZPos( 1 );
	m_pServerList->AddActionSignalTarget( this );
	m_pServerList->SetMultiSelectEnabled( false );

	// Image index 0 is reserved for empty cells.
	auto* icons = new vgui2::ImageList( false );
	m_passwordIcon = icons->AddImage( vgui2::scheme()->GetImage( "servers/icon_password", false ) );
	m_pServerList->SetImageList( icons, true );
	m_countryFlags = std::make_unique<CServerCountryFlags>( *icons, BrowserPixels( 16 ) );

	const int iconColumn = vgui2::ListPanel::COLUMN_FIXEDSIZE | vgui2::ListPanel::COLUMN_IMAGE;
	m_pServerList->AddColumnHeader( Country, "Flag", "", BrowserPixels( 20 ), iconColumn );
	m_pServerList->AddColumnHeader( Password, "Pass", "", BrowserPixels( 16 ), iconColumn );
	m_pServerList->AddColumnHeader( Bots, "Bots", "Bots", BrowserPixels( 40 ), vgui2::ListPanel::COLUMN_FIXEDSIZE );
	m_pServerList->SetColumnHeaderImage( Password,
		icons->AddImage( vgui2::scheme()->GetImage( "servers/icon_password_column", false ) ) );
	m_pServerList->SetColumnHeaderTooltip( Password, "#ServerBrowser_PasswordColumn_Tooltip" );
	m_pServerList->SetColumnHeaderTooltip( Bots, "#ServerBrowser_BotColumn_Tooltip" );
	m_pServerList->AddColumnHeader( Name, "Name", "#ServerBrowser_Servers", BrowserPixels( 130 ),
		BrowserPixels( 120 ), 3000, vgui2::ListPanel::COLUMN_RESIZEWITHWINDOW );
	m_pServerList->AddColumnHeader( Mode, "Mode", "Mode", BrowserPixels( 82 ), 0 );
	m_pServerList->AddColumnHeader( Players, "Players", "#ServerBrowser_Players", BrowserPixels( 74 ), 0 );
	m_pServerList->AddColumnHeader( Map, "Map", "#ServerBrowser_Map", BrowserPixels( 116 ), 0 );
	m_pServerList->AddColumnHeader( Ping, "Ping", "Ping", BrowserPixels( 48 ), 0 );
	m_pServerList->AddColumnHeader( Friends, "Friends", "#ServerBrowser_FriendsTab", BrowserPixels( 108 ), 0 );
	m_pServerList->SetColumnVisible( Friends, false );
	if ( IsRussian() )
	{
		m_pServerList->SetColumnHeaderText( Bots, const_cast<wchar_t*>( L"\u0411\u043e\u0442\u044b" ) );
		m_pServerList->SetColumnHeaderText( Mode, const_cast<wchar_t*>( L"\u0420\u0435\u0436\u0438\u043c" ) );
		m_pServerList->SetColumnHeaderText( Ping, const_cast<wchar_t*>( L"\u041f\u0438\u043d\u0433" ) );
	}
	m_pServerList->SetSortFunc( Players, SortByPlayers );
	m_pServerList->SetSortFunc( Ping, SortByPing ); // CN build: pure latency, no RU/CIS priority
	m_pServerList->SetColumnSortable( Password, false );
	m_pServerList->SetColumnSortable( Bots, false );
	m_pServerList->SetColumnSortable( Country, false );
	m_pServerList->SetSortColumn( Ping );
	m_pServerList->SetEmptyListText( "#ServerBrowser_NoInternetGames" );

	// Filter bar (hidden until the Filters button is pressed).
	m_pPingFilter = new CServerComboBox( this, 4 );
	m_pRegionFilter = new CServerComboBox( this, 2 );
	m_pMapFilter = new CServerTextEntry( this, "MapFilter" );
	m_pMapFilter->SetMaximumCharCount( 31 );
	m_pPingLabel = new CServerLabel( this, "PingLabel", "#ServerBrowser_Latency" );
	m_pMapLabel = new CServerLabel( this, "MapLabel", "#ServerBrowser_Map" );
	m_pRegionLabel = new CServerLabel( this, "RegionLabel", LocalText( L"Region", L"\u0420\u0435\u0433\u0438\u043e\u043d" ) );
	m_pRegionFilter->AddItem( "#ServerBrowser_World", NULL );
	m_regionalItem = m_pRegionFilter->AddItem( LocalText( L"Russia / CIS", L"\u0420\u043e\u0441\u0441\u0438\u044f / \u0421\u041d\u0413" ), NULL );
	m_pRegionFilter->ActivateItemByRow( 0 );
	m_pRegionFilter->AddActionSignalTarget( this );
	m_pPingFilter->AddItem( "#ServerBrowser_All", NULL );
	m_ping50Item = m_pPingFilter->AddItem( "#ServerBrowser_LessThan50", NULL );
	m_ping100Item = m_pPingFilter->AddItem( "#ServerBrowser_LessThan100", NULL );
	m_ping250Item = m_pPingFilter->AddItem( "#ServerBrowser_LessThan250", NULL );
	m_pPingFilter->ActivateItemByRow( 0 );
	m_pPingFilter->AddActionSignalTarget( this );
	m_pMapFilter->AddActionSignalTarget( this );

	m_pFilterNotFull = new CServerCheckButton( this, "NotFull", "#ServerBrowser_ServerNotFull" );
	m_pFilterHasPlayers = new CServerCheckButton( this, "HasPlayers", "#ServerBrowser_HasUsersPlaying" );
	m_pFilterNoPassword = new CServerCheckButton( this, "NoPassword", "#ServerBrowser_IsNotPasswordProtected" );
	for ( auto* filter : { m_pFilterNotFull, m_pFilterHasPlayers, m_pFilterNoPassword } )
		filter->AddActionSignalTarget( this );
	UpdateFilterVisibility();

	m_pContextMenu = new vgui2::Menu( this, "ServerContextMenu" );
	m_pContextMenu->AddMenuItem( "#ServerBrowser_ConnectToServer", "ConnectSelected", this, NULL );
	m_pContextMenu->AddMenuItem( "#ServerBrowser_ViewServerInfo", "ViewPlayers", this, NULL );
	m_pContextMenu->AddMenuItem( "#ServerBrowser_AddServerToFavorites", "AddFavorite", this, NULL );
	m_pContextMenu->SetVisible( false );
	m_pSettingsMenu = new vgui2::Menu( this, "ServerSettingsMenu" );
	m_pSettingsMenu->AddMenuItem( "#ServerBrowser_Filter", "Filters", this, NULL );
	m_pSettingsMenu->AddMenuItem( "#ServerBrowser_Latency", "SortByPing", this, NULL );
	m_pSettingsMenu->AddMenuItem( "#ServerBrowser_ServerName", "SortByName", this, NULL );
	m_pSettingsMenu->SetVisible( false );

	m_pResponse = new CServerListResponse( this );
	m_pMatchmaking = SteamInternal_FindOrCreateUserInterface(
		SteamAPI_GetHSteamUser(), kCommunityMatchmaking );

	if ( g_pTaskbar )
		g_pTaskbar->AddTask( GetVPanel() );
}

CServerBrowserDialog::~CServerBrowserDialog()
{
	CancelInfoQueries();
	ReleaseRequest();
	delete m_pResponse;
}

void CServerBrowserDialog::Activate()
{
	BaseClass::Activate();

	if ( !m_hasOpened )
	{
		m_hasOpened = true;
		SelectTab( m_currentTab );
		InvalidateLayout( true, false );
	}
}

void CServerBrowserDialog::OnClose()
{
	CancelInfoQueries();
	StopRefresh();
	BaseClass::OnClose();
}

void CServerBrowserDialog::ApplySchemeSettings( vgui2::IScheme* scheme )
{
	BaseClass::ApplySchemeSettings( scheme );
	SetTitleFont( GetBrowserFont( scheme ) );
	StyleBrowserMenu( GetSysMenu(), scheme );
	StyleBrowserMenu( m_pContextMenu, scheme );
	StyleBrowserMenu( m_pSettingsMenu, scheme );
}

void CServerBrowserDialog::OnThink()
{
	BaseClass::OnThink();
	const int count = m_pServerList->GetItemCount();
	if ( count == m_displayedCount )
		return;
	m_displayedCount = count;
	const wchar_t* label = vgui2::localize()->Find( "#ServerBrowser_Servers" );
	wchar_t header[96];
	swprintf( header, sizeof( header ) / sizeof( header[0] ), L"%ls (%d)", label ? label : L"Servers", count );
	m_pServerList->SetColumnHeaderText( Name, header );
}

void CServerBrowserDialog::PerformLayout()
{
	BaseClass::PerformLayout();

	const int margin = BrowserPixels( 8 );
	const int footerInset = BrowserPixels( 6 );
	const int footerLeft = margin + footerInset;
	const int buttonHeight = BrowserPixels( 24 );
	const int wide = GetWide();
	const int tall = GetTall();

	vgui2::Button* tabs[] = { m_pInternet, m_pFavoritesTab, m_pHistoryTab, m_pLAN, m_pFriendsTab };
	const int tabWidths[] = { 81, 89, 74, 121, 68 };
	const int tabY = ( std::max )( 32, BrowserPixels( 35 ) );
	int tabX = margin;
	for ( int i = 0; i < 5; ++i )
	{
		const int tabWidth = BrowserPixels( tabWidths[i] );
		const bool active = i == static_cast<int>( m_currentTab );
		const int topInset = active ? 0 : BrowserPixels( 1 );
		tabs[i]->SetBounds( tabX, tabY + topInset, tabWidth, buttonHeight - topInset + ( active ? 1 : 0 ) );
		tabs[i]->SetZPos( 2 );
		tabX += tabWidth + 1;
	}
	const int gearSize = BrowserPixels( 20 );
	m_pSettings->SetBounds( wide - margin - gearSize, tabY + ( buttonHeight - gearSize ) / 2, gearSize, gearSize );

	const int statusHeight = BrowserPixels( 19 );
	const int actionY = tall - margin - buttonHeight - statusHeight;
	const int connectWidth = BrowserPixels( 102 );
	const int connectX = wide - footerLeft - connectWidth;
	int listBottom = actionY - margin;
	if ( IsDiscoveryTab() && m_bFiltersVisible )
	{
		const int row1 = listBottom - BrowserPixels( 58 );
		const int row2 = row1 + BrowserPixels( 30 );
		const int checkWidth = ( wide - 2 * footerLeft ) / 3;
		const int pingX = footerLeft + checkWidth;
		const int regionX = pingX + checkWidth;
		const int mapLabel = BrowserPixels( 56 ), pingLabel = BrowserPixels( 66 ), regionLabel = BrowserPixels( 60 );
		m_pMapLabel->SetBounds( footerLeft, row1, mapLabel, buttonHeight );
		m_pMapFilter->SetBounds( footerLeft + mapLabel, row1, checkWidth - mapLabel - margin, buttonHeight );
		m_pPingLabel->SetBounds( pingX, row1, pingLabel, buttonHeight );
		m_pPingFilter->SetBounds( pingX + pingLabel, row1, checkWidth - pingLabel - margin, buttonHeight );
		m_pRegionLabel->SetBounds( regionX, row1, regionLabel, buttonHeight );
		m_pRegionFilter->SetBounds( regionX + regionLabel, row1, 3 * checkWidth + footerLeft - regionX - regionLabel, buttonHeight );
		m_pFilterNotFull->SetBounds( footerLeft, row2, checkWidth, buttonHeight );
		m_pFilterHasPlayers->SetBounds( footerLeft + checkWidth, row2, checkWidth, buttonHeight );
		m_pFilterNoPassword->SetBounds( footerLeft + 2 * checkWidth, row2, checkWidth, buttonHeight );
		listBottom = row1 - margin;
	}
	if ( m_pAddress->IsVisible() )
	{
		const int addX = connectX - BrowserPixels( 118 );
		m_pAddressLabel->SetBounds( footerLeft, actionY, BrowserPixels( 80 ), buttonHeight );
		m_pAddress->SetBounds( footerLeft + BrowserPixels( 86 ), actionY, addX - footerLeft - BrowserPixels( 94 ), buttonHeight );
		m_pAddServer->SetBounds( addX, actionY, BrowserPixels( 110 ), buttonHeight );
	}
	const int pageTop = tabY + buttonHeight;
	const int pageBorder = 1;
	const int tableTop = pageTop + BrowserPixels( 7 );
	const int pageBottom = actionY + buttonHeight + footerInset;
	m_pFilterSurface->SetBounds( margin + pageBorder, listBottom - pageBorder,
		wide - 2 * ( margin + pageBorder ), pageBottom - listBottom );
	m_pListPage->SetBounds( margin, pageTop, wide - 2 * margin, pageBottom - pageTop );
	m_pServerList->SetBounds( margin + pageBorder, tableTop,
		wide - 2 * ( margin + pageBorder ), listBottom - tableTop - pageBorder );
	tabs[static_cast<int>( m_currentTab )]->MoveToFront();
	m_pStatus->SetBounds( margin, pageBottom, wide - 2 * margin, statusHeight );
	m_pFilters->SetBounds( footerLeft, actionY, BrowserPixels( 106 ), buttonHeight );
	m_pFilterSummary->SetBounds( footerLeft + BrowserPixels( 118 ), actionY, wide - BrowserPixels( 456 ), buttonHeight );
	m_pConnect->SetBounds( connectX, actionY, connectWidth, buttonHeight );
	m_pStop->SetBounds( wide - footerLeft - BrowserPixels( 208 ), actionY, BrowserPixels( 98 ), buttonHeight );
	m_pRefresh->SetBounds( wide - footerLeft - BrowserPixels( 320 ), actionY, BrowserPixels( 106 ), buttonHeight );
}

void CServerBrowserDialog::OnCommand( const char* command )
{
	if ( !stricmp( command, "Close" ) )
	{
		OnClose();
		return;
	}

	if ( !stricmp( command, "Refresh" ) )
	{
		Refresh();
		return;
	}

	if ( !stricmp( command, "StopRefresh" ) )
	{
		StopRefresh();
		return;
	}

	if ( !stricmp( command, "ServerListSettings" ) )
	{
		vgui2::Menu::PlaceContextMenu( m_pSettings, m_pSettingsMenu );
		return;
	}

	if ( !stricmp( command, "SortByPing" ) || !stricmp( command, "SortByName" ) )
	{
		m_pServerList->SetSortFunc( Ping, SortByPing );
		m_pServerList->SetSortColumn( !stricmp( command, "SortByPing" ) ? Ping : Name );
		m_pServerList->SortList();
		return;
	}

	if ( !stricmp( command, "Filters" ) )
	{
		ToggleFilters();
		return;
	}

	if ( !stricmp( command, "TabInternet" ) )
	{
		SelectTab( Tab::Internet );
		return;
	}
	if ( !stricmp( command, "TabFavorites" ) )
	{
		SelectTab( Tab::Favorites );
		return;
	}
	if ( !stricmp( command, "TabHistory" ) )
	{
		SelectTab( Tab::History );
		return;
	}
	if ( !stricmp( command, "TabLAN" ) )
	{
		SelectTab( Tab::LAN );
		return;
	}
	if ( !stricmp( command, "TabFriends" ) )
	{
		SelectTab( Tab::Friends );
		return;
	}

	if ( !stricmp( command, "ConnectSelected" ) )
	{
		ConnectSelected();
		return;
	}

	if ( !stricmp( command, "Connect" ) )
	{
		char typed[128];
		m_pAddress->GetText( typed, sizeof( typed ) );
		if ( m_pAddress->IsVisible() && typed[0] )
			ConnectAddress( typed );
		else
			ConnectSelected();
		return;
	}

	if ( !stricmp( command, "AddServer" ) )
	{
		char address[128];
		m_pAddress->GetText( address, sizeof( address ) );
		char normalized[128];
		if ( NormalizeAddress( address, normalized, sizeof( normalized ) ) )
		{
			RememberAddress( m_favorites, normalized, 64 );
			SaveServerLists();
			m_pAddress->SetText( "" );
			SelectTab( Tab::Favorites );
		}
		else
		{
			m_pStatus->SetText( "#ServerBrowser_AddServerError" );
		}
		return;
	}

	if ( !stricmp( command, "AddFavorite" ) )
	{
		KeyValues* selected = m_pServerList->GetItem( m_pServerList->GetSelectedItem( 0 ) );
		if ( selected )
		{
			RememberAddress( m_favorites, selected->GetString( "Address" ), 64 );
			SaveServerLists();
		}
		return;
	}

	if ( !stricmp( command, "ViewPlayers" ) )
	{
		ViewPlayers();
		return;
	}

	BaseClass::OnCommand( command );
}

static bool HasTypedAddress( vgui2::TextEntry* entry )
{
	char text[8];
	entry->GetText( text, sizeof( text ) );
	return text[0] != '\0';
}

void CServerBrowserDialog::OnItemSelected()
{
	m_pConnect->SetEnabled( m_pServerList->GetSelectedItemsCount() > 0
		|| ( m_pAddress->IsVisible() && HasTypedAddress( m_pAddress ) ) );
}

void CServerBrowserDialog::OnTextChanged()
{
	ApplyFilters();
	OnItemSelected();
}

void CServerBrowserDialog::OnItemDoubleClicked()
{
	ConnectSelected();
}

void CServerBrowserDialog::ReleaseRequest()
{
	if ( !m_request || !m_pMatchmaking )
		return;

	auto* matchmaking = static_cast<ISteamMatchmakingServers002*>( m_pMatchmaking );
	void* request = m_request;
	m_request = nullptr;
	matchmaking->CancelQuery( request );
	matchmaking->ReleaseRequest( request );
}

void CServerBrowserDialog::StopRefresh()
{
	m_pickRandomPending = false;
	if ( !m_request )
		return;
	ReleaseRequest();
	m_pRefresh->SetEnabled( true );
	m_pStop->SetEnabled( false );
	m_pStatus->SetText( "" );
}

void CServerBrowserDialog::CancelInfoQueries()
{
	if ( m_pMatchmaking )
	{
		auto* matchmaking = static_cast<ISteamMatchmakingServers002*>( m_pMatchmaking );
		if ( m_playerQuery >= 0 ) { matchmaking->CancelServerQuery( m_playerQuery ); m_playerQuery = -1; }
		if ( m_pingQuery >= 0 ) { matchmaking->CancelServerQuery( m_pingQuery ); m_pingQuery = -1; }
		if ( m_rulesQuery >= 0 ) { matchmaking->CancelServerQuery( m_rulesQuery ); m_rulesQuery = -1; }
	}
	m_infoItem = -1;
	s_playersResponse.info = nullptr;
	s_playersResponse.dialog = nullptr;
	s_pingResponse.dialog = nullptr;
	s_rulesResponse.info = nullptr;
	s_rulesResponse.dialog = nullptr;
	if ( s_infoDialog )
	{
		s_infoDialog->SetVisible( false );
		s_infoDialog->MarkForDeletion();
		s_infoDialog = nullptr;
	}
}

bool CServerBrowserDialog::IsDiscoveryTab() const
{
	return m_currentTab == Tab::Internet || m_currentTab == Tab::LAN;
}

void CServerBrowserDialog::SelectTab( Tab tab )
{
	m_pickRandomPending = false;
	CancelInfoQueries();
	ReleaseRequest();
	m_currentTab = tab;
	CServerTabButton* tabs[] = {
		static_cast<CServerTabButton*>( m_pInternet ), static_cast<CServerTabButton*>( m_pFavoritesTab ),
		static_cast<CServerTabButton*>( m_pHistoryTab ), static_cast<CServerTabButton*>( m_pLAN ),
		static_cast<CServerTabButton*>( m_pFriendsTab )
	};
	for ( int index = 0; index < 5; ++index )
		tabs[index]->SetActive( index == static_cast<int>( tab ) );
	InvalidateLayout( false, false );

	const bool discovery = IsDiscoveryTab();
	const bool favorites = tab == Tab::Favorites;
	const bool friends = tab == Tab::Friends;
	m_pRefresh->SetVisible( discovery || friends );
	m_pStop->SetVisible( discovery || friends );
	m_pFilters->SetVisible( discovery );
	m_pFilterSummary->SetVisible( discovery );
	m_pSettings->SetVisible( discovery );
	m_pAddressLabel->SetVisible( favorites );
	m_pAddress->SetVisible( favorites );
	m_pAddServer->SetVisible( favorites );
	m_pServerList->SetColumnVisible( Friends, friends );
	m_pStatus->SetText( "" );
	UpdateFilterVisibility();

	if ( friends )
		ShowFriendsList();
	else if ( discovery )
		Refresh();
	else if ( favorites )
		ShowSavedList( m_favorites, "#ServerBrowser_NoFavoriteServers" );
	else if ( tab == Tab::History )
		ShowSavedList( m_history, "#ServerBrowser_NoServersPlayed" );
	OnItemSelected();
	ApplyFilters();
}

void CServerBrowserDialog::ShowFriends()
{
	m_hasOpened = true;
	SelectTab( Tab::Friends );
	BaseClass::Activate();
}

void CServerBrowserDialog::PickRandomServer()
{
	if ( m_currentTab != Tab::Internet )
		SelectTab( Tab::Internet );
	if ( SelectRandomServer() )
		return;
	if ( !m_request && m_pServerList->GetItemCount() == 0 )
		Refresh();
	m_pickRandomPending = m_request != nullptr;
	if ( !m_pickRandomPending )
		m_pStatus->SetText( "#ServerBrowser_NoInternetGames" );
}

bool CServerBrowserDialog::SelectRandomServer()
{
	int selected = -1;
	int eligible = 0;
	const int count = m_pServerList->GetItemCount();
	for ( int row = 0; row < count; ++row )
	{
		const int id = m_pServerList->GetItemIDFromRow( row );
		KeyValues* server = m_pServerList->GetItem( id );
		if ( !server || server->GetInt( "HasPassword" )
			|| server->GetInt( "PlayerCount" ) >= server->GetInt( "PlayerLimit" ) )
			continue;
		if ( rand() % ++eligible == 0 )
			selected = id;
	}
	if ( selected < 0 )
		return false;
	m_pServerList->SetSingleSelectedItem( selected );
	m_pServerList->ScrollToItem( selected );
	OnItemSelected();
	return true;
}

void CServerBrowserDialog::Refresh()
{
	CancelInfoQueries();
	ReleaseRequest();
	if ( m_currentTab == Tab::Friends )
	{
		ShowFriendsList();
		return;
	}
	m_pServerList->RemoveAll();
	OnItemSelected();
	m_pServerList->SetEmptyListText( "" );

	if ( !m_pMatchmaking )
		m_pMatchmaking = SteamInternal_FindOrCreateUserInterface(
			SteamAPI_GetHSteamUser(), kCommunityMatchmaking );
	if ( !m_pMatchmaking )
	{
		m_pStatus->SetText( "#ServerBrowser_UnableToQueryMasters" );
		return;
	}

	auto* matchmaking = static_cast<ISteamMatchmakingServers002*>( m_pMatchmaking );
	if ( m_currentTab == Tab::LAN )
	{
		m_request = matchmaking->RequestLANServerList( 10, m_pResponse );
	}
	else
	{
		MatchMakingKeyValuePair_t filter = {};
		snprintf( filter.m_szKey, sizeof( filter.m_szKey ), "%s", "gamedir" );
		snprintf( filter.m_szValue, sizeof( filter.m_szValue ), "%s", "cstrike" );
		MatchMakingKeyValuePair_t* filters[] = { &filter };
		m_request = matchmaking->RequestInternetServerList( 10, filters, 1, m_pResponse );
	}

	m_pRefresh->SetEnabled( !m_request );
	m_pStop->SetEnabled( m_request != nullptr );
	m_pStatus->SetText( m_request ? "#ServerBrowser_RefreshingServerList" : "#ServerBrowser_UnableToQueryMasters" );
}

void CServerBrowserDialog::AddServer( const char* address, const char* name,
	const char* map, int players, int maxPlayers, int ping, const char* tags,
	bool password, int bots, unsigned short queryPort, unsigned resolvedIP )
{
	auto cleanName = ReadDisplayText( name );
	if ( cleanName.empty() )
		cleanName = ReadDisplayText( address );

	char cleanMap[32];
	CleanDisplayText( map, cleanMap, sizeof( cleanMap ) );
	char playerText[32];
	if ( players >= 0 && maxPlayers >= 0 )
		snprintf( playerText, sizeof( playerText ), "%d / %d", players, maxPlayers );
	else
		snprintf( playerText, sizeof( playerText ), "%s", "-" );

	char pingText[32];
	if ( ping >= 0 )
		snprintf( pingText, sizeof( pingText ), "%d", ping );
	else
		snprintf( pingText, sizeof( pingText ), "%s", "-" );

	int item = m_pServerList->GetItem( address );
	KeyValues* server = m_pServerList->GetItem( item );
	const bool isNew = !server;
	if ( isNew )
		server = new KeyValues( address );
	server->SetInt( "Pass", password ? m_passwordIcon : 0 );
	if ( players >= 0 && bots >= 0 )
		server->SetInt( "Bots", bots );
	else
		server->SetString( "Bots", "-" );
	unsigned ip, port;
	char country[3] = {};
	if ( !resolvedIP && ReadIPv4Address( address, ip, port ) )
		resolvedIP = ip;
	server->SetInt( "Flag", resolvedIP ? m_countryFlags->GetImageIndex( resolvedIP, country ) :
		m_countryFlags->GetUnknownImageIndex() );
	server->SetString( "Country", country );
	server->SetInt( "Regional", m_currentTab == Tab::Internet && IsRegionalCountry( country ) );
	server->SetWString( "Name", cleanName.c_str() );
	if ( m_currentTab == Tab::Friends )
		server->SetWString( "Friends", m_friendNames[address].c_str() );
	server->SetString( "Mode", players >= 0 ? GetServerMode( tags, name, map ) : "-" );
	server->SetString( "Map", cleanMap[0] ? cleanMap : "-" );
	server->SetString( "Players", playerText );
	server->SetString( "Ping", pingText );
	server->SetString( "Address", address );
	server->SetInt( "PlayerCount", players );
	server->SetInt( "PlayerLimit", maxPlayers );
	server->SetInt( "PingValue", ping );
	server->SetInt( "HasPassword", password );
	if ( queryPort )
		m_queryPorts[address] = queryPort;
	const auto savedPort = m_queryPorts.find( address );
	server->SetInt( "QueryPort", savedPort != m_queryPorts.end() ? savedPort->second : 0 );
	server->SetInt( "ResolvedIP", static_cast<int>( resolvedIP ) );
	if ( isNew )
		item = m_pServerList->AddItem( server, 0, false, IsDiscoveryTab() );
	else
		m_pServerList->ApplyItemChanges( item );
	if ( IsDiscoveryTab() && !PassesFilters( server ) )
		m_pServerList->SetItemVisible( item, false );
	if ( isNew )
		server->deleteThis();
}

void CServerBrowserDialog::ConnectSelected()
{
	if ( m_pServerList->GetSelectedItemsCount() == 0 )
	{
		m_pConnect->SetEnabled( false );
		return;
	}

	KeyValues* selected = m_pServerList->GetItem( m_pServerList->GetSelectedItem( 0 ) );
	if ( !selected )
		return;

	ConnectAddress( selected->GetString( "Address", "" ) );
}

void CServerBrowserDialog::ConnectAddress( const char* address )
{
	if ( !engine )
		return;

	char text[128];
	if ( !NormalizeAddress( address, text, sizeof( text ) ) )
	{
		m_pStatus->SetText( "#ServerBrowser_AddServerError" );
		return;
	}

	char command[160];
	snprintf( command, sizeof( command ), "connect %s\n", text );
	engine->pfnClientCmd( command );
	RememberAddress( m_history, text, 32 );
	SaveServerLists();
	OnClose();
}

void CServerBrowserDialog::RememberAddress( std::vector<std::string>& list, const char* address, int cap )
{
	if ( !address || !address[0] )
		return;
	for ( const std::string& item : list )
	{
		if ( !stricmp( item.c_str(), address ) )
			return;
	}
	list.push_back( address );
	while ( (int)list.size() > cap )
		list.erase( list.begin() );
}

void CServerBrowserDialog::SaveServerLists()
{
	if ( !vgui2::filesystem() )
		return;

	FileHandle_t file = vgui2::filesystem()->Open( "serverbrowser_servers.txt", "wt", "CONFIG" );
	if ( !file )
		return;

	const auto save = [&]( const std::vector<std::string>& list, const char* kind )
	{
		for ( const auto& item : list )
		{
			const auto queryPort = m_queryPorts.find( item );
			const unsigned port = queryPort != m_queryPorts.end() ? queryPort->second : 0;
			vgui2::filesystem()->FPrintf( file, (char*)"%s %s %u\n", kind, item.c_str(), port );
		}
	};
	save( m_favorites, "favorite" );
	save( m_history, "history" );
	vgui2::filesystem()->Close( file );
}

void CServerBrowserDialog::LoadServerLists()
{
	if ( !vgui2::filesystem() )
		return;

	FileHandle_t file = vgui2::filesystem()->Open( "serverbrowser_servers.txt", "rt", "CONFIG" );
	if ( !file )
		return;

	char line[160];
	while ( vgui2::filesystem()->ReadLine( line, sizeof( line ), file ) )
	{
		char kind[16] = { 0 };
		char address[96] = { 0 };
		unsigned queryPort = 0;
		if ( sscanf( line, "%15s %95s %u", kind, address, &queryPort ) < 2 )
			continue;
		char normalized[128];
		if ( !NormalizeAddress( address, normalized, sizeof( normalized ) ) )
			continue;
		if ( !stricmp( kind, "favorite" ) )
			RememberAddress( m_favorites, normalized, 64 );
		else if ( !stricmp( kind, "history" ) )
			RememberAddress( m_history, normalized, 32 );
		if ( queryPort && queryPort <= 65535 )
			m_queryPorts[normalized] = static_cast<uint16>( queryPort );
	}
	vgui2::filesystem()->Close( file );
}

void CServerBrowserDialog::ShowSavedList( const std::vector<std::string>& list, const char* emptyText )
{
	m_pServerList->RemoveAll();
	m_pServerList->SetEmptyListText( emptyText );
	std::vector<const char*> addresses;
	std::vector<uint16> queryPorts;
	for ( auto entry = list.rbegin(); entry != list.rend(); ++entry )
	{
		AddServer( entry->c_str() );
		addresses.push_back( entry->c_str() );
		const auto port = m_queryPorts.find( *entry );
		queryPorts.push_back( port != m_queryPorts.end() ? port->second : 0 );
	}
	if ( !m_pMatchmaking )
		m_pMatchmaking = SteamInternal_FindOrCreateUserInterface( SteamAPI_GetHSteamUser(), kCommunityMatchmaking );
	if ( m_pMatchmaking && !addresses.empty() )
	{
		auto* matchmaking = static_cast<ISteamMatchmakingServers002*>( m_pMatchmaking );
		m_request = matchmaking->RequestAddressList( addresses.data(), queryPorts.data(),
			static_cast<unsigned>( addresses.size() ), m_pResponse );
	}
	m_pRefresh->SetEnabled( !m_request );
	m_pStop->SetEnabled( m_request != nullptr );
	if ( m_request )
		m_pStatus->SetText( "#ServerBrowser_RefreshingServerList" );
}

void CServerBrowserDialog::ShowFriendsList()
{
	m_friendNames.clear();
	std::vector<std::string> addresses;
	if ( auto* friends = SteamFriends() )
	{
		const int count = friends->GetFriendCount( k_EFriendFlagImmediate );
		for ( int i = 0; i < count; ++i )
		{
			const CSteamID friendID = friends->GetFriendByIndex( i, k_EFriendFlagImmediate );
			FriendGameInfo_t game = {};
			if ( !friends->GetFriendGamePlayed( friendID, &game ) || game.m_gameID.AppID() != 10 ||
				!game.m_unGameIP || !game.m_usGamePort )
				continue;

			char ip[24], address[32];
			FormatAddress( game.m_unGameIP, ip, sizeof( ip ) );
			snprintf( address, sizeof( address ), "%s:%u", ip, static_cast<unsigned>( game.m_usGamePort ) );
			auto [entry, first] = m_friendNames.try_emplace( address );
			if ( first )
				addresses.emplace_back( address );
			auto name = ReadDisplayText( friends->GetFriendPersonaName( friendID ) );
			if ( !name.empty() )
			{
				if ( !entry->second.empty() )
					entry->second += L", ";
				entry->second += name;
			}
			if ( game.m_usQueryPort && game.m_usQueryPort < FriendGameInfo_t::QUERY_PORT_ERROR )
				m_queryPorts[address] = game.m_usQueryPort;
		}
	}
	ShowSavedList( addresses, "#ServerBrowser_NoFriendsServers" );
}

void CServerBrowserDialog::ViewPlayers()
{
	const int item = m_pServerList->GetSelectedItem( 0 );
	KeyValues* selected = m_pServerList->GetItem( item );
	if ( !selected )
		return;

	CancelInfoQueries();
	const char* address = selected->GetString( "Address" );
	s_infoDialog = new CServerInfoDialog( this, address );
	s_infoDialog->SetSummary( selected->GetWString( "Name", L"" ), selected->GetString( "Map", "" ),
		selected->GetInt( "PlayerCount" ), selected->GetInt( "PlayerLimit" ), selected->GetInt( "PingValue" ) );
	s_infoDialog->Activate();

	unsigned ip = 0, port = 0;
	ReadIPv4Address( address, ip, port );
	if ( !ip )
		ip = static_cast<unsigned>( selected->GetInt( "ResolvedIP" ) );
	if ( !m_pMatchmaking || !ip )
		return;
	port = selected->GetInt( "QueryPort", 0 ) ? selected->GetInt( "QueryPort" ) : port;
	if ( !port )
		return;
	m_infoItem = item;
	auto* matchmaking = static_cast<ISteamMatchmakingServers002*>( m_pMatchmaking );
	s_playersResponse.dialog = this;
	s_playersResponse.info = s_infoDialog;
	s_pingResponse.dialog = this;
	s_rulesResponse.dialog = this;
	s_rulesResponse.info = s_infoDialog;
	m_pingQuery = matchmaking->PingServer( ip, static_cast<uint16>( port ), &s_pingResponse );
	m_playerQuery = matchmaking->PlayerDetails( ip, static_cast<uint16>( port ), &s_playersResponse );
	m_rulesQuery = matchmaking->ServerRules( ip, static_cast<uint16>( port ), &s_rulesResponse );
	if ( m_playerQuery < 0 )
		OnPlayersComplete( false );
	if ( m_rulesQuery < 0 )
		OnRulesComplete( false );
}

void CServerBrowserDialog::OnPlayersComplete( bool responded )
{
	m_playerQuery = -1;
	if ( s_infoDialog )
		s_infoDialog->SetPlayerQueryStatus( responded ? "#ServerBrowser_ServerHasNoPlayers" : "#ServerBrowser_ServerNotResponding" );
}

void CServerBrowserDialog::OnRulesComplete( bool responded )
{
	m_rulesQuery = -1;
	if ( s_infoDialog )
		s_infoDialog->SetRuleQueryStatus( responded ? "" : "#ServerBrowser_ServerNotResponding" );
}

void CServerBrowserDialog::OnPingFailed()
{
	m_pingQuery = -1;
}

void CServerBrowserDialog::ApplyServerInfo( const char* name, const char* map, int players, int maxPlayers, int ping )
{
	m_pingQuery = -1;
	if ( s_infoDialog )
		s_infoDialog->SetSummary( ReadDisplayText( name ), map, players, maxPlayers, ping );

	KeyValues* row = m_pServerList->GetItem( m_infoItem );
	if ( !row )
		return;
	const auto cleanName = ReadDisplayText( name );
	if ( !cleanName.empty() )
		row->SetWString( "Name", cleanName.c_str() );
	char clean[128];
	CleanDisplayText( map, clean, sizeof( clean ) );
	row->SetString( "Map", clean[0] ? clean : "-" );
	char count[32];
	snprintf( count, sizeof( count ), "%d / %d", players, maxPlayers );
	row->SetString( "Players", count );
	snprintf( count, sizeof( count ), "%d", ping );
	row->SetString( "Ping", count );
	row->SetInt( "PlayerCount", players );
	row->SetInt( "PlayerLimit", maxPlayers );
	row->SetInt( "PingValue", ping );
	m_pServerList->ApplyItemChanges( m_infoItem );
	ApplyFilters();
}

void CServerBrowserDialog::ServerResponded( void* request, int server )
{
	if ( request != m_request || !m_pMatchmaking )
		return;

	auto* matchmaking = static_cast<ISteamMatchmakingServers002*>( m_pMatchmaking );
	GServerItem* details = matchmaking->GetServerDetails( request, server );
	if ( !details )
		return;
	if ( m_currentTab != Tab::LAN && stricmp( details->m_szGameDir, "cstrike" ) != 0 )
		return;

	char ip[24], address[32];
	FormatAddress( details->m_NetAdr.m_unIP, ip, sizeof( ip ) );
	snprintf( address, sizeof( address ), "%s:%u", ip, static_cast<unsigned>( details->m_NetAdr.m_usConnectionPort ) );
	AddServer( details->m_szRequestedAddress[0] ? details->m_szRequestedAddress : address,
		details->m_szServerName, details->m_szMap, details->m_nPlayers,
		details->m_nMaxPlayers, details->m_nPing,
		details->m_szGameTags, details->m_bPassword, details->m_nBotPlayers, details->m_NetAdr.m_usQueryPort,
		details->m_NetAdr.m_unIP );
}

void CServerBrowserDialog::RefreshComplete( void* request, int response )
{
	if ( request != m_request )
		return;

	const bool pickRandom = m_pickRandomPending;
	StopRefresh();
	m_pServerList->SortList();
	if ( m_currentTab == Tab::Favorites || m_currentTab == Tab::History )
		return;
	if ( pickRandom && !SelectRandomServer() )
		m_pStatus->SetText( "#ServerBrowser_NoInternetGames" );
	const char* emptyText = "#ServerBrowser_NoInternetGames";
	if ( m_currentTab == Tab::LAN )
		emptyText = "#ServerBrowser_NoLanServers";
	else if ( m_currentTab == Tab::Friends )
		emptyText = "#ServerBrowser_NoFriendsServers";
	else if ( response == 1 )
		emptyText = "#ServerBrowser_NoInternetGamesResponded";
	else if ( response == 2 )
		emptyText = "#ServerBrowser_MasterServerHasNoServersListed";
	m_pServerList->SetEmptyListText( emptyText );
}

void CServerBrowserDialog::ToggleFilters()
{
	m_bFiltersVisible = !m_bFiltersVisible;
	UpdateFilterVisibility();
}

void CServerBrowserDialog::UpdateFilterVisibility()
{
	vgui2::Panel* widgets[] = {
		m_pFilterSurface, m_pPingFilter, m_pMapFilter, m_pMapLabel, m_pPingLabel, m_pRegionFilter, m_pRegionLabel,
		m_pFilterNotFull, m_pFilterHasPlayers, m_pFilterNoPassword
	};
	for ( vgui2::Panel* widget : widgets )
		widget->SetVisible( IsDiscoveryTab() && m_bFiltersVisible );
	InvalidateLayout( false, false );
}

void CServerBrowserDialog::ApplyFilters()
{
	if ( !IsDiscoveryTab() )
		return;
	if ( m_currentTab == Tab::LAN )
		m_pFilterSummary->SetText( "#ServerBrowser_LanTab" );
	else if ( m_pRegionFilter->GetActiveItem() == m_regionalItem )
		m_pFilterSummary->SetText( LocalText( L"Counter-Strike; Russia / CIS", L"Counter-Strike; \u0420\u043e\u0441\u0441\u0438\u044f / \u0421\u041d\u0413" ) );
	else
		m_pFilterSummary->SetText( LocalText( L"Counter-Strike; Worldwide", L"Counter-Strike; \u0412\u0435\u0441\u044c \u043c\u0438\u0440" ) );
	for ( int item = m_pServerList->FirstItem(); item != m_pServerList->InvalidItemID(); item = m_pServerList->NextItem( item ) )
		m_pServerList->SetItemVisible( item, PassesFilters( m_pServerList->GetItem( item ) ) );
	m_pServerList->SortList();
	OnItemSelected();
}

bool CServerBrowserDialog::PassesFilters( KeyValues* server ) const
{
	if ( m_currentTab == Tab::Internet && m_pRegionFilter->GetActiveItem() == m_regionalItem )
	{
		if ( !IsRegionalCountry( server->GetString( "Country" ) ) )
			return false;
	}
	const int players = server->GetInt( "PlayerCount" );
	const int maxPlayers = server->GetInt( "PlayerLimit" );
	if ( m_pFilterNotFull->IsSelected() && maxPlayers > 0 && players >= maxPlayers )
		return false;
	if ( m_pFilterHasPlayers->IsSelected() && players <= 0 )
		return false;
	if ( m_pFilterNoPassword->IsSelected() && server->GetInt( "HasPassword" ) )
		return false;

	// Never parse the localized combo text: "All" is not a filter value.
	const int pingItem = m_pPingFilter->GetActiveItem();
	int maxPing = 0;
	if ( pingItem == m_ping50Item ) maxPing = 50;
	else if ( pingItem == m_ping100Item ) maxPing = 100;
	else if ( pingItem == m_ping250Item ) maxPing = 250;
	if ( maxPing > 0 && server->GetInt( "PingValue" ) >= maxPing )
		return false;

	char text[128];
	m_pMapFilter->GetText( text, sizeof( text ) );
	return ContainsNoCase( server->GetString( "Map" ), text );
}

void CServerBrowserDialog::OnOpenContextMenu( int itemID )
{
	if ( itemID < 0 || !m_pContextMenu )
		return;
	m_pServerList->SetSingleSelectedItem( itemID );
	vgui2::Menu::PlaceContextMenu( m_pServerList, m_pContextMenu );
}
