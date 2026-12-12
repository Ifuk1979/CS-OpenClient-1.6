//========= Copyright © 1996-2001, Valve LLC, All rights reserved. ============
//
// Purpose: Implements all the functions exported by the GameUI dll
//
// $NoKeywords: $
//=============================================================================

#include "GameUI_Interface.h"
#include "BasePanel.h"
#include "CareerGame.h"
#include "LoadingDialog.h"
#include "ModInfo.h"
#include "Sys_Utils.h"
#include "Taskbar.h"
#include "VGuiSystemModuleLoader.h"
#include "common/ienginevgui.h"

#include "IBaseUI.h"
#include "igameuifuncs.h"
#include "cl_dll/IGameClientExports.h"
#include "vgui/ILocalize.h"
#include "vgui/ISurface.h"
#include "vgui/ISystem.h"
#include "vgui/IVGui.h"
#include "vgui/KeyValues.h"
#include "vgui_controls/Controls.h"
#include "../engine/controls.h"
#include "wrect.h"
#include "cl_dll.h"
#include "FileSystem.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#include "TestScriptController.h"
#endif

#ifdef GetCurrentTime
#undef GetCurrentTime
#endif

#ifndef _WIN32
#include <strings.h>
#define stricmp strcasecmp
#define strnicmp strncasecmp
#endif

cl_enginefunc_t gEngfuncs;
cl_enginefuncs_s* engine;
CTaskbar* g_pTaskbar;
CGameUI* g_pGameUI;
IEngineVGui* g_pEngineVGUI;
IGameClientExports* g_pGameClientExports;
IFriendsUser* g_pFriendsUser;
IBaseSystem* g_pSystemWrapper;
IBaseUI* baseuifuncs;
IGameUIFuncs* gameuifuncs;
vgui2::ISurface* enginesurfacefuncs;
static CBasePanel* staticPanel;
vgui2::DHANDLE<CLoadingDialog> g_hLoadingDialog;

CGameUI g_GameUI;
EXPOSE_SINGLE_INTERFACE_GLOBALVAR( CGameUI, IGameUI, "GameUI007", g_GameUI );

IEngineVGui* EngineVGUI()
{
	return g_pEngineVGUI;
}

#ifndef _WIN32
void RunVguiTestScript()
{
}

void CGameUI::RunVguiTestScript( const char* filename )
{
	if ( !m_hTestScriptController.Get() )
		m_hTestScriptController = new vgui2::TestScriptController;
	m_hTestScriptController.Get()->ExecuteScript( filename );
}
#endif

#ifdef _WIN32
static WHANDLE g_hMutex;
static WHANDLE g_hWaitMutex;

static int __stdcall EnumFunc( WHANDLE window, int )
{
	unsigned int message = Sys_RegisterWindowMessage( "ShutdownValvePlatform" );
	Sys_PostMessage( window, message, 0, 1 );
	return 1;
}
#endif

//-----------------------------------------------------------------------------
// Purpose: singleton accessor
//-----------------------------------------------------------------------------
CGameUI* GameUI()
{
	return &g_GameUI;
}

IGameClientExports* GameClientExports()
{
	return g_pGameClientExports;
}

#ifdef _MSC_VER
#pragma warning( suppress: 26495 )
#endif
//-----------------------------------------------------------------------------
// Purpose: Constructor
//-----------------------------------------------------------------------------
CGameUI::CGameUI()
{
	m_iGameIP = 0;
	m_bTryingToLoadTracker = false;
	g_pGameUI = this;
	m_iGamePort = 0;
	m_flProgressStartTime = 0;
	m_pszCurrentProgressType = "";
	m_bActivatedUI = false;
	m_bIsRunningOnDeck = false;
}

//-----------------------------------------------------------------------------
// Purpose: Destructor
//-----------------------------------------------------------------------------
CGameUI::~CGameUI()
{
	g_pGameUI = NULL;
}

void CGameUI::Initialize( CreateInterfaceFn* factories, int count )
{
//	TRACE_FUNCTION("CGameUI::Initialize");
	CreateInterfaceFn engineFactory = factories[0];
	CreateInterfaceFn clientFactory = count > 5 ? factories[5] : NULL;
	m_iNumFactories = count;
	m_FactoryList[0] = Sys_GetFactoryThis();
	m_FactoryList[1] = engineFactory;
	m_FactoryList[2] = factories[1];
	m_FactoryList[3] = factories[2];
	m_FactoryList[4] = clientFactory;
	vgui2::VGuiControls_Init( "GameUI", m_FactoryList, count );
	vgui2::localize()->AddFile( vgui2::filesystem(), "resource/gameui_%language%.txt" );
	staticPanel = new CBasePanel;
	staticPanel->SetBounds( 0, 0, 400, 300 );
	staticPanel->SetPaintBorderEnabled( false );
	staticPanel->SetPaintBackgroundEnabled( true );
	staticPanel->SetPaintEnabled( false );
	staticPanel->SetVisible( true );
	staticPanel->SetMouseInputEnabled( false );
	staticPanel->SetKeyBoardInputEnabled( false );
	g_pEngineVGUI = (IEngineVGui*)engineFactory( "VEngineVGui001", NULL );
	if ( g_pEngineVGUI )
		staticPanel->SetParent( g_pEngineVGUI->GetPanel( PANEL_GAMEUIDLL ) );
	gameuifuncs = (IGameUIFuncs*)engineFactory( "VENGINE_GAMEUIFUNCS_VERSION001", NULL );
	enginesurfacefuncs = (vgui2::ISurface*)engineFactory( "VGUI_Surface026", NULL );
	baseuifuncs = (IBaseUI*)engineFactory( "BaseUI001", NULL );
	if ( clientFactory )
		g_pGameClientExports = (IGameClientExports*)clientFactory( "GameClientExports001", NULL );
	m_flRetryPlatformReleaseMessageTime = 0;
}

void CGameUI::Start( cl_enginefuncs_s* engineFunctions, int, IBaseSystem* system )
{
//	TRACE_FUNCTION("CGameUI::Start");
//	m_pMaster = NULL;
	m_pMaster = NULL;
	memcpy( &gEngfuncs, engineFunctions, sizeof( gEngfuncs ) );
	g_pSystemWrapper = system;
	engine = &gEngfuncs;
	ModInfo()->LoadCurrentGameInfo();
	strncpy( m_szPlatformDir, "platform", sizeof( m_szPlatformDir ) );
	// setup config file directory
	char configDir[512];
	strcpy( configDir, m_szPlatformDir );
#ifdef _WIN32
	strcat( configDir, "\\" );
#else
	strcat( configDir, "/" );
#endif
	strcat( configDir, "config" );
	vgui2::filesystem()->AddSearchPath( configDir, "CONFIG" );
#ifdef _WIN32
#ifdef _MSC_VER
#pragma warning( suppress: 6031 )
#endif
	_mkdir( configDir );
#else
	mkdir( configDir, 0777 );
#endif
	vgui2::ivgui()->DPrintf( "Platform config directory: %s\n", configDir );
	vgui2::system()->SetUserConfigFile( "InGameDialogConfig.vdf", "CONFIG" );
	vgui2::localize()->AddFile( vgui2::filesystem(), "resource/platform_%language%.txt" );
	vgui2::localize()->AddFile( vgui2::filesystem(), "resource/vgui_%language%.txt" );
	if ( !stricmp( vgui2::surface()->GetLanguage(), "russian" ) )
	{
		// These controls are absent from older Russian resource packs.
		const struct { const char* name; const wchar_t* english; const wchar_t* russian; } strings[] = {
			{ "GameUI_Content", L"Content", L"\u041a\u043e\u043d\u0442\u0435\u043d\u0442" },
			{ "GameUI_ContentRestart", L"Note: changing some content options will cause the game to exit and restart.", L"\u041d\u0435\u043a\u043e\u0442\u043e\u0440\u044b\u0435 \u0438\u0437\u043c\u0435\u043d\u0435\u043d\u0438\u044f \u0432\u0441\u0442\u0443\u043f\u044f\u0442 \u0432 \u0441\u0438\u043b\u0443 \u043f\u043e\u0441\u043b\u0435 \u043f\u0435\u0440\u0435\u0437\u0430\u043f\u0443\u0441\u043a\u0430 \u0438\u0433\u0440\u044b." },
			{ "GameUI_ColorPrimary", L"Primary", L"\u041e\u0441\u043d\u043e\u0432\u043d\u043e\u0439" },
			{ "GameUI_ColorSecondary", L"Secondary", L"\u0414\u043e\u043f\u043e\u043b\u043d\u0438\u0442\u0435\u043b\u044c\u043d\u044b\u0439" },
			{ "GameUI_WidescreenFOV", L"Allow widescreen Field of View", L"\u0428\u0438\u0440\u043e\u043a\u043e\u044d\u043a\u0440\u0430\u043d\u043d\u044b\u0439 \u0443\u0433\u043e\u043b \u043e\u0431\u0437\u043e\u0440\u0430" },
		};
		for ( const auto& entry : strings )
		{
			const wchar_t* value = vgui2::localize()->Find( entry.name );
			if ( !value || !wcscmp( value, entry.english ) )
				vgui2::localize()->AddString( entry.name, const_cast<wchar_t*>( entry.russian ), "GameUI" );
		}
	}
	// Standalone builds may lack the platform localization files used by the loading dialogs.
	const bool russian = !stricmp( vgui2::surface()->GetLanguage(), "russian" );
	const struct { const char* token; const wchar_t* english; const wchar_t* russian; } loadingText[] = {
		{ "CS16_Customization", L"\u81ea\u5b9a\u4e49", L"\u041a\u0430\u0441\u0442\u043e\u043c\u0438\u0437\u0430\u0446\u0438\u044f" },
		{ "CS16_Password", L"VIP/\u7ba1\u7406\u5458\u8bbf\u95ee\u5bc6\u7801", L"\u041f\u0430\u0440\u043e\u043b\u044c \u0434\u043b\u044f VIP/Admin \u0434\u043e\u0441\u0442\u0443\u043f\u0430" },
		{ "CS16_Radar", L"\u96f7\u8fbe", L"\u0420\u0430\u0434\u0430\u0440" },
		{ "CS16_ConsoleColors", L"\u989c\u8272\u4e0e\u80cc\u666f", L"\u0426\u0432\u0435\u0442\u0430 \u0438 \u0444\u043e\u043d" },
		{ "CS16_ConsoleTypography", L"\u5b57\u4f53", L"\u0428\u0440\u0438\u0444\u0442" },
		{ "CS16_ConsoleBehavior", L"\u884c\u4e3a", L"\u041f\u043e\u0432\u0435\u0434\u0435\u043d\u0438\u0435" },
		{ "CS16_ConsoleFrame", L"\u7a97\u53e3\u8fb9\u6846", L"\u0420\u0430\u043c\u043a\u0430 \u043e\u043a\u043d\u0430" },
		{ "CS16_ConsoleBackground", L"\u8f93\u51fa\u80cc\u666f", L"\u0424\u043e\u043d \u0432\u044b\u0432\u043e\u0434\u0430" },
		{ "CS16_ConsoleText", L"\u8f93\u51fa\u6587\u672c", L"\u0422\u0435\u043a\u0441\u0442 \u0432\u044b\u0432\u043e\u0434\u0430" },
		{ "CS16_ConsoleDebug", L"\u8c03\u8bd5\u6587\u672c", L"\u041e\u0442\u043b\u0430\u0434\u043e\u0447\u043d\u044b\u0439 \u0442\u0435\u043a\u0441\u0442" },
		{ "CS16_ConsoleInputBackground", L"\u8f93\u5165\u80cc\u666f", L"\u0424\u043e\u043d \u0441\u0442\u0440\u043e\u043a\u0438 \u0432\u0432\u043e\u0434\u0430" },
		{ "CS16_ConsoleInputText", L"\u8f93\u5165\u6587\u672c", L"\u0422\u0435\u043a\u0441\u0442 \u0432\u0432\u043e\u0434\u0430" },
		{ "CS16_ConsoleOpacity", L"\u80cc\u666f\u4e0d\u900f\u660e\u5ea6", L"\u041d\u0435\u043f\u0440\u043e\u0437\u0440\u0430\u0447\u043d\u043e\u0441\u0442\u044c \u0444\u043e\u043d\u0430" },
		{ "CS16_ConsoleFontSize", L"\u5b57\u53f7\u504f\u79fb", L"\u0420\u0430\u0437\u043c\u0435\u0440 \u0448\u0440\u0438\u0444\u0442\u0430" },
		{ "CS16_ConsoleMonospace", L"\u7b49\u5bbd\u5b57\u4f53", L"\u041c\u043e\u043d\u043e\u0448\u0438\u0440\u0438\u043d\u043d\u044b\u0439 \u0448\u0440\u0438\u0444\u0442" },
		{ "CS16_ConsoleScrollback", L"\u8f93\u51fa\u6eda\u52a8", L"\u041f\u0440\u043e\u043a\u0440\u0443\u0442\u043a\u0430 \u0432\u044b\u0432\u043e\u0434\u0430" },
		{ "CS16_ConsoleSuggestions", L"\u547d\u4ee4\u63d0\u793a", L"\u041f\u043e\u0434\u0441\u043a\u0430\u0437\u043a\u0438 \u043a\u043e\u043c\u0430\u043d\u0434" },
		{ "CS16_ConsoleEcho", L"\u663e\u793a\u8f93\u5165\u7684\u547d\u4ee4", L"\u041f\u043e\u043a\u0430\u0437\u044b\u0432\u0430\u0442\u044c \u0432\u0432\u0435\u0434\u0451\u043d\u043d\u044b\u0435 \u043a\u043e\u043c\u0430\u043d\u0434\u044b" },
		{ "CS16_ConsoleSampleOutput", L"\u63a7\u5236\u53f0\u5c31\u7eea\u3002", L"\u041a\u043e\u043d\u0441\u043e\u043b\u044c \u0433\u043e\u0442\u043e\u0432\u0430." },
		{ "CS16_ConsoleSampleDebug", L"[debug] \u793a\u4f8b\u8f93\u51fa", L"[debug] \u041f\u0440\u0438\u043c\u0435\u0440 \u0432\u044b\u0432\u043e\u0434\u0430" },
		{ "CS16_ConsoleChrome", L"\u7a97\u53e3\u63a7\u4ef6", L"\u042d\u043b\u0435\u043c\u0435\u043d\u0442\u044b \u043a\u043e\u043d\u0441\u043e\u043b\u0438" },
		{ "CS16_ConsoleTypographyBehavior", L"\u5b57\u4f53\u4e0e\u884c\u4e3a", L"\u0428\u0440\u0438\u0444\u0442 \u0438 \u043f\u043e\u0432\u0435\u0434\u0435\u043d\u0438\u0435" },
		{ "CS16_ConsoleTitleColor", L"\u7a97\u53e3\u6807\u9898", L"\u0417\u0430\u0433\u043e\u043b\u043e\u0432\u043e\u043a \u043e\u043a\u043d\u0430" },
		{ "CS16_ConsoleCloseGlyph", L"\u5173\u95ed\u56fe\u6807", L"\u0426\u0432\u0435\u0442 \u043a\u0440\u0435\u0441\u0442\u0438\u043a\u0430" },
		{ "CS16_ConsoleCloseFill", L"\u5173\u95ed\u6309\u94ae\u80cc\u666f", L"\u0424\u043e\u043d \u043a\u0440\u0435\u0441\u0442\u0438\u043a\u0430" },
		{ "CS16_ConsoleResizeGrip", L"\u7f29\u653e\u62d6\u67c4", L"\u0423\u0433\u043e\u043b \u0438\u0437\u043c\u0435\u043d\u0435\u043d\u0438\u044f \u0440\u0430\u0437\u043c\u0435\u0440\u0430" },
		{ "CS16_ConsoleScrollTrack", L"\u6eda\u52a8\u6761\u8f68\u9053", L"\u0414\u043e\u0440\u043e\u0436\u043a\u0430 \u043f\u0440\u043e\u043a\u0440\u0443\u0442\u043a\u0438" },
		{ "CS16_ConsoleScrollThumb", L"\u6eda\u52a8\u6761\u6ed1\u5757", L"\u041f\u043e\u043b\u0437\u0443\u043d\u043e\u043a \u043f\u0440\u043e\u043a\u0440\u0443\u0442\u043a\u0438" },
		{ "CS16_ConsoleScrollWidth", L"\u6eda\u52a8\u6761\u5bbd\u5ea6", L"\u0428\u0438\u0440\u0438\u043d\u0430 \u043f\u043e\u043b\u043e\u0441\u044b" },
		{ "CS16_ConsoleSubmitFill", L"\u63d0\u4ea4\u6309\u94ae\u80cc\u666f", L"\u0424\u043e\u043d \xab\u041f\u043e\u0434\u0442\u0432\u0435\u0440\u0434\u0438\u0442\u044c\xbb" },
		{ "CS16_ConsoleSubmitText", L"\u63d0\u4ea4\u6309\u94ae\u6587\u672c", L"\u0422\u0435\u043a\u0441\u0442 \xab\u041f\u043e\u0434\u0442\u0432\u0435\u0440\u0434\u0438\u0442\u044c\xbb" },
		{ "CS16_ConsoleCaret", L"\u8f93\u5165\u5149\u6807", L"\u041a\u0430\u0440\u0435\u0442\u043a\u0430 \u0432\u0432\u043e\u0434\u0430" },
		{ "CS16_ConsoleSelectionFill", L"\u9009\u533a\u80cc\u666f", L"\u0424\u043e\u043d \u0432\u044b\u0434\u0435\u043b\u0435\u043d\u0438\u044f" },
		{ "CS16_ConsoleSelectionText", L"\u9009\u4e2d\u6587\u672c", L"\u0422\u0435\u043a\u0441\u0442 \u0432\u044b\u0434\u0435\u043b\u0435\u043d\u0438\u044f" },
		{ "CS16_ConsoleSuggestionFill", L"\u63d0\u793a\u80cc\u666f", L"\u0424\u043e\u043d \u043f\u043e\u0434\u0441\u043a\u0430\u0437\u043e\u043a" },
		{ "CS16_ConsoleSuggestionText", L"\u63d0\u793a\u6587\u672c", L"\u0422\u0435\u043a\u0441\u0442 \u043f\u043e\u0434\u0441\u043a\u0430\u0437\u043e\u043a" },
		{ "CS16_ConsoleSelectionSuggestions", L"\u9009\u533a\u4e0e\u63d0\u793a", L"\u0412\u044b\u0434\u0435\u043b\u0435\u043d\u0438\u0435 \u0438 \u043f\u043e\u0434\u0441\u043a\u0430\u0437\u043a\u0438" },
		{ "CS16_ConsoleSampleVersion", L"Counter-Strike 1.6", L"Counter-Strike 1.6" },
		{ "CS16_ConsoleSampleRenderer", L"[debug] \u6e32\u67d3\u5668\uff1aOpenGL", L"[debug] \u0420\u0435\u043d\u0434\u0435\u0440: OpenGL" },
		{ "CS16_ConsoleSampleEcho", L"CS 1.6", L"CS 1.6" },
		{ "CS16_ConsoleSampleDone", L"[debug] \u547d\u4ee4\u5df2\u5b8c\u6210", L"[debug] \u041a\u043e\u043c\u0430\u043d\u0434\u0430 \u0432\u044b\u043f\u043e\u043b\u043d\u0435\u043d\u0430" },
		{ "CS16_Chat", L"\u804a\u5929", L"\u0427\u0430\u0442" },
		{ "CS16_ChatPreset", L"\u9009\u62e9\u9884\u8bbe", L"\u0412\u044b\u0431\u0440\u0430\u0442\u044c \u0441\u0442\u0438\u043b\u044c" },
		{ "CS16_ChatPresetCompact", L"\u7d27\u51d1", L"\u041a\u043e\u043c\u043f\u0430\u043a\u0442\u043d\u044b\u0439" },
		{ "CS16_ChatPresetReadable", L"\u6613\u8bfb", L"\u041a\u0440\u0443\u043f\u043d\u044b\u0439 \u0442\u0435\u043a\u0441\u0442" },
		{ "CS16_ChatPresetCompetitive", L"\u6bd4\u8d5b", L"\u041c\u0430\u0442\u0447" },
		{ "CS16_ChatPresetTerminal", L"\u7ec8\u7aef", L"\u0422\u0435\u0440\u043c\u0438\u043d\u0430\u043b" },
		{ "CS16_ChatRestore", L"\u64a4\u9500\u672a\u5e94\u7528\u7684\u66f4\u6539", L"\u041e\u0442\u043c\u0435\u043d\u0438\u0442\u044c \u0438\u0437\u043c\u0435\u043d\u0435\u043d\u0438\u044f" },
		{ "CS16_ChatEnabled", L"\u663e\u793a\u804a\u5929", L"\u041f\u043e\u043a\u0430\u0437\u044b\u0432\u0430\u0442\u044c \u0447\u0430\u0442" },
		{ "CS16_ChatSize", L"\u6587\u5b57\u5927\u5c0f", L"\u0420\u0430\u0437\u043c\u0435\u0440 \u0442\u0435\u043a\u0441\u0442\u0430" },
		{ "CS16_ChatWidth", L"\u5bbd\u5ea6 (%)", L"\u0428\u0438\u0440\u0438\u043d\u0430 (%)" },
		{ "CS16_ChatLines", L"\u53ef\u89c1\u884c\u6570", L"\u041a\u043e\u043b\u0438\u0447\u0435\u0441\u0442\u0432\u043e \u0441\u0442\u0440\u043e\u043a" },
		{ "CS16_ChatLifetime", L"\u663e\u793a\u65f6\u957f (\u79d2)", L"\u0412\u0440\u0435\u043c\u044f \u043f\u043e\u043a\u0430\u0437\u0430 (\u0441\u0435\u043a)" },
		{ "CS16_ChatX", L"\u6c34\u5e73\u504f\u79fb (%)", L"\u0421\u0434\u0432\u0438\u0433 \u0432\u043f\u0440\u0430\u0432\u043e (%)" },
		{ "CS16_ChatY", L"\u5782\u76f4\u504f\u79fb (%)", L"\u0421\u0434\u0432\u0438\u0433 \u0432\u0432\u0435\u0440\u0445 (%)" },
		{ "CS16_ChatSpacing", L"\u884c\u8ddd", L"\u0418\u043d\u0442\u0435\u0440\u0432\u0430\u043b \u0441\u0442\u0440\u043e\u043a" },
		{ "CS16_ChatBackgroundOpacity", L"\u80cc\u666f\u4e0d\u900f\u660e\u5ea6", L"\u041d\u0435\u043f\u0440\u043e\u0437\u0440\u0430\u0447\u043d\u043e\u0441\u0442\u044c \u0444\u043e\u043d\u0430" },
		{ "CS16_ChatShadow", L"\u6587\u5b57\u9634\u5f71", L"\u0422\u0435\u043d\u044c \u0442\u0435\u043a\u0441\u0442\u0430" },
		{ "CS16_ChatBold", L"\u7c97\u4f53", L"\u0416\u0438\u0440\u043d\u044b\u0439 \u0448\u0440\u0438\u0444\u0442" },
		{ "CS16_ChatTeamColors", L"\u961f\u4f0d\u540d\u79f0\u989c\u8272", L"\u041a\u043e\u043c\u0430\u043d\u0434\u043d\u044b\u0435 \u0446\u0432\u0435\u0442\u0430" },
		{ "CS16_ChatText", L"\u6d88\u606f\u6587\u672c", L"\u0422\u0435\u043a\u0441\u0442 \u0441\u043e\u043e\u0431\u0449\u0435\u043d\u0438\u0439" },
		{ "CS16_ChatT", L"\u6050\u6016\u5206\u5b50", L"\u0422\u0435\u0440\u0440\u043e\u0440\u0438\u0441\u0442\u044b" },
		{ "CS16_ChatCT", L"\u53cd\u6050\u7cbe\u82f1", L"\u041a\u043e\u043d\u0442\u0440-\u0442\u0435\u0440\u0440\u043e\u0440\u0438\u0441\u0442\u044b" },
		{ "CS16_ChatSpec", L"\u89c2\u5bdf\u8005", L"\u041d\u0430\u0431\u043b\u044e\u0434\u0430\u0442\u0435\u043b\u0438" },
		{ "CS16_ChatLocation", L"\u4f4d\u7f6e\u989c\u8272", L"\u0426\u0432\u0435\u0442 \u043b\u043e\u043a\u0430\u0446\u0438\u0438" },
		{ "CS16_ChatBackground", L"\u80cc\u666f", L"\u0424\u043e\u043d \u0447\u0430\u0442\u0430" },
		{ "CS16_ChatSample1", L"[CT] \u963f\u5386\u514b\u65af\uff1a\u597d\u67aa\u6cd5\uff01", L"[CT] \u0410\u043b\u0435\u043a\u0441: \u0425\u043e\u0440\u043e\u0448\u0438\u0439 \u0432\u044b\u0441\u0442\u0440\u0435\u043b!" },
		{ "CS16_ChatSample2", L"[T] \u9a6c\u514b\u65af\uff1a\u5c0f\u5fc3\u70b8\u5f39\uff01", L"[T] \u041c\u0430\u043a\u0441: \u0411\u0435\u0440\u0435\u0433\u0438\u0442\u0435 \u0431\u043e\u043c\u0431\u0443!" },
		{ "CS16_ChatSample3", L"[SPEC] \u798f\u514b\u65af\uff1aGG :)", L"[SPEC] \u041b\u0438\u0441: GG :)" },
		{ "CS16_ChatSample4", L"\u670d\u52a1\u5668\uff1a\u73a9\u5f97\u5f00\u5fc3\uff01", L"\u0421\u0435\u0440\u0432\u0435\u0440: \u0423\u0434\u0430\u0447\u043d\u043e\u0439 \u0438\u0433\u0440\u044b!" },
		{ "CS16_ChatLayout", L"\u804a\u5929\u5e03\u5c40", L"\u0420\u0430\u0441\u043f\u043e\u043b\u043e\u0436\u0435\u043d\u0438\u0435 \u0438 \u0440\u0430\u0437\u043c\u0435\u0440" },
		{ "CS16_ChatAppearance", L"\u5916\u89c2", L"\u0412\u043d\u0435\u0448\u043d\u0438\u0439 \u0432\u0438\u0434" },
		{ "CS16_ChatFontFamily", L"\u5b57\u4f53", L"\u0428\u0440\u0438\u0444\u0442" },
		{ "CS16_ChatPadding", L"\u80cc\u666f\u5185\u8fb9\u8ddd", L"\u041e\u0442\u0441\u0442\u0443\u043f\u044b \u043f\u043e\u0434\u043b\u043e\u0436\u043a\u0438" },
		{ "CS16_ChatBorderWidth", L"\u80cc\u666f\u8fb9\u6846", L"\u0422\u043e\u043b\u0449\u0438\u043d\u0430 \u0440\u0430\u043c\u043a\u0438" },
		{ "CS16_ChatShadowOffset", L"\u9634\u5f71\u8ddd\u79bb", L"\u0421\u043c\u0435\u0449\u0435\u043d\u0438\u0435 \u0442\u0435\u043d\u0438" },
		{ "CS16_ChatOutlineWidth", L"\u6587\u5b57\u63cf\u8fb9", L"\u041e\u0431\u0432\u043e\u0434\u043a\u0430 \u0442\u0435\u043a\u0441\u0442\u0430" },
		{ "CS16_ChatTimestamps", L"\u6d88\u606f\u65f6\u95f4\uff08\u5730\u56fe\uff09", L"\u0412\u0440\u0435\u043c\u044f \u0441\u043e\u043e\u0431\u0449\u0435\u043d\u0438\u0439 (\u043a\u0430\u0440\u0442\u0430)" },
		{ "CS16_ChatServerMessages", L"\u663e\u793a\u670d\u52a1\u5668\u6d88\u606f", L"\u0421\u043e\u043e\u0431\u0449\u0435\u043d\u0438\u044f \u0441\u0435\u0440\u0432\u0435\u0440\u0430" },
		{ "CS16_ChatExpireIndividually", L"\u6bcf\u884c\u72ec\u7acb\u8ba1\u65f6", L"\u0422\u0430\u0439\u043c\u0435\u0440 \u0434\u043b\u044f \u043a\u0430\u0436\u0434\u043e\u0439 \u0441\u0442\u0440\u043e\u043a\u0438" },
		{ "CS16_ChatHideOnScoreboard", L"\u6253\u5f00 TAB \u65f6\u9690\u85cf\u804a\u5929", L"\u0421\u043a\u0440\u044b\u0432\u0430\u0442\u044c \u0447\u0430\u0442 \u043f\u0440\u0438 TAB" },
		{ "CS16_ChatNewestFirst", L"\u6700\u65b0\u6d88\u606f\u5728\u9876\u90e8", L"\u041d\u043e\u0432\u044b\u0435 \u0441\u043e\u043e\u0431\u0449\u0435\u043d\u0438\u044f \u0441\u0432\u0435\u0440\u0445\u0443" },
		{ "CS16_ChatBorderOpacity", L"\u8fb9\u6846\u4e0d\u900f\u660e\u5ea6", L"\u041d\u0435\u043f\u0440\u043e\u0437\u0440\u0430\u0447\u043d\u043e\u0441\u0442\u044c \u0440\u0430\u043c\u043a\u0438" },
		{ "CS16_ChatAlliesOnly", L"\u4ec5\u663e\u793a\u672c\u961f", L"\u0422\u043e\u043b\u044c\u043a\u043e \u0441\u0432\u043e\u044f \u043a\u043e\u043c\u0430\u043d\u0434\u0430" },
		{ "CS16_ChatHideSpectators", L"\u9690\u85cf\u89c2\u5bdf\u8005\u804a\u5929", L"\u0421\u043a\u0440\u044b\u0432\u0430\u0442\u044c \u0440\u0435\u043f\u043b\u0438\u043a\u0438 \u0437\u0440\u0438\u0442\u0435\u043b\u0435\u0439" },
		{ "CS16_ChatMessageSound", L"\u65b0\u6d88\u606f\u63d0\u793a\u97f3", L"\u0417\u0432\u0443\u043a \u043d\u043e\u0432\u043e\u0433\u043e \u0441\u043e\u043e\u0431\u0449\u0435\u043d\u0438\u044f" },
		{ "CS16_ChatCompactBackground", L"\u7d27\u51d1\u80cc\u666f", L"\u041a\u043e\u043c\u043f\u0430\u043a\u0442\u043d\u0430\u044f \u043f\u043e\u0434\u043b\u043e\u0436\u043a\u0430" },
		{ "CS16_ChatBorderColor", L"\u8fb9\u6846\u989c\u8272", L"\u0426\u0432\u0435\u0442 \u0440\u0430\u043c\u043a\u0438" },
		{ "CS16_ChatShadowColor", L"\u9634\u5f71\u989c\u8272", L"\u0426\u0432\u0435\u0442 \u0442\u0435\u043d\u0438" },
		{ "CS16_ChatOutlineColor", L"\u63cf\u8fb9\u989c\u8272", L"\u0426\u0432\u0435\u0442 \u043e\u0431\u0432\u043e\u0434\u043a\u0438" },
		{ "CS16_ChatTimestampColor", L"\u65f6\u95f4\u6233\u989c\u8272", L"\u0426\u0432\u0435\u0442 \u0432\u0440\u0435\u043c\u0435\u043d\u0438" },
		{ "CS16_ServerFilters", L"\u670d\u52a1\u5668\u663e\u793a\u8fc7\u6ee4", L"\u0424\u0438\u043b\u044c\u0442\u0440\u044b \u0441\u0435\u0440\u0432\u0435\u0440\u043d\u044b\u0445 \u043d\u0430\u0434\u043f\u0438\u0441\u0435\u0439" },
		{ "CS16_HideServerHud", L"\u9690\u85cf\u63d2\u4ef6\u6392\u540d\u4e0e HUD", L"\u0421\u043a\u0440\u044b\u0432\u0430\u0442\u044c \u0440\u0430\u043d\u0433\u0438 \u0438 HUD \u043f\u043b\u0430\u0433\u0438\u043d\u043e\u0432" },
		{ "CS16_HideServerCenter", L"\u9690\u85cf\u81ea\u5b9a\u4e49\u4e2d\u592e\u6587\u672c", L"\u0421\u043a\u0440\u044b\u0432\u0430\u0442\u044c \u0441\u043e\u043e\u0431\u0449\u0435\u043d\u0438\u044f \u043f\u043e \u0446\u0435\u043d\u0442\u0440\u0443" },
		{ "CS16_HideServerMotd", L"\u8df3\u8fc7\u670d\u52a1\u5668 MOTD", L"\u041d\u0435 \u043f\u043e\u043a\u0430\u0437\u044b\u0432\u0430\u0442\u044c MOTD" },
		{ "CS16_AvatarLabel", L"\u8bb0\u5206\u677f\u5934\u50cf", L"\u0410\u0432\u0430\u0442\u0430\u0440 \u0432 TAB" },
		{ "CS16_AvatarAuto", L"\u81ea\u52a8", L"\u0410\u0432\u0442\u043e\u043c\u0430\u0442\u0438\u0447\u0435\u0441\u043a\u0438" },
		{ "CS16_AvatarDefaultT", L"T \u961f", L"\u0422 \u2014 \u043a\u043e\u043c\u0430\u043d\u0434\u043d\u044b\u0439" },
		{ "CS16_AvatarDefaultCT", L"CT \u961f", L"\u041a\u0422 \u2014 \u043a\u043e\u043c\u0430\u043d\u0434\u043d\u044b\u0439" },
		{ "CS16_NetworkIdentity", L"\u73a9\u5bb6\u4e0e\u8bbf\u95ee", L"\u0418\u0433\u0440\u043e\u043a \u0438 \u0434\u043e\u0441\u0442\u0443\u043f" },
		{ "CS16_NetworkSpray", L"\u55b7\u6f06", L"\u0413\u0440\u0430\u0444\u0444\u0438\u0442\u0438" },
		{ "CS16_ServerChatText", L"\u5728\u804a\u5929\u4e2d\u663e\u793a\u670d\u52a1\u5668\u6587\u672c", L"\u041f\u043e\u043a\u0430\u0437\u044b\u0432\u0430\u0442\u044c \u0442\u0435\u043a\u0441\u0442 \u0441\u0435\u0440\u0432\u0435\u0440\u0430 \u0432 \u0447\u0430\u0442\u0435" },
		{ "CS16_ServerFilterHint", L"\u540c\u65f6\u9690\u85cf\u5e7f\u544a\u548c\u5176\u4ed6\u63d2\u4ef6 HUD \u8986\u76d6\u5c42\u3002", L"\u0422\u0430\u043a\u0436\u0435 \u0441\u043a\u0440\u044b\u0432\u0430\u0435\u0442 \u0440\u0435\u043a\u043b\u0430\u043c\u0443 \u0438 \u0434\u0440\u0443\u0433\u0438\u0435 HUD-\u043d\u0430\u0434\u043f\u0438\u0441\u0438 \u0441\u0435\u0440\u0432\u0435\u0440\u0430." },
		{ "CS16_RandomizeAppearance", L"\u968f\u673a", L"\u0421\u043b\u0443\u0447\u0430\u0439\u043d\u044b\u0439 \u0432\u0430\u0440\u0438\u0430\u043d\u0442" },
		{ "CS16_RadarPreview", L"\u5b9e\u65f6\u9884\u89c8", L"\u041f\u0440\u0435\u0434\u043f\u0440\u043e\u0441\u043c\u043e\u0442\u0440" },
		{ "CS16_RadarDefaults", L"\u6062\u590d\u9ed8\u8ba4", L"\u041f\u043e \u0443\u043c\u043e\u043b\u0447\u0430\u043d\u0438\u044e" },
		{ "CS16_RadarChooseColor", L"\u9009\u62e9", L"\u0412\u044b\u0431\u0440\u0430\u0442\u044c" },
		{ "CS16_RadarCone", L"\u663e\u793a\u89c6\u91ce\u9525", L"\u041f\u043e\u043a\u0430\u0437\u044b\u0432\u0430\u0442\u044c \u0443\u0433\u043e\u043b \u043e\u0431\u0437\u043e\u0440\u0430" },
		{ "CS16_RadarBackgroundRGB", L"\u80cc\u666f RGB", L"\u0424\u043e\u043d RGB" },
		{ "CS16_RadarOutlineRGB", L"\u63cf\u8fb9 RGB", L"\u041a\u043e\u043d\u0442\u0443\u0440 RGB" },
		{ "CS16_RadarConeRGB", L"\u89c6\u91ce\u9525 RGB", L"\u0423\u0433\u043e\u043b RGB" },
		{ "CS16_RadarConeOpacity", L"\u89c6\u91ce\u9525\u4e0d\u900f\u660e\u5ea6", L"\u042f\u0440\u043a\u043e\u0441\u0442\u044c \u0443\u0433\u043b\u0430" },
		{ "CS16_Crosshair", L"\u51c6\u661f", L"\u041f\u0440\u0438\u0446\u0435\u043b" },
		{ "CS16_CrosshairColor", L"\u989c\u8272", L"\u0426\u0432\u0435\u0442" },
		{ "CS16_CrosshairDynamic", L"\u52a8\u6001\u51c6\u661f", L"\u0414\u0438\u043d\u0430\u043c\u0438\u0447\u0435\u0441\u043a\u0438\u0439 \u043f\u0440\u0438\u0446\u0435\u043b" },
		{ "CS16_CrosshairObserver", L"\u89c2\u6218\u65f6\u663e\u793a\u51c6\u661f", L"\u041f\u0440\u0438\u0446\u0435\u043b \u0432 \u0440\u0435\u0436\u0438\u043c\u0435 \u043d\u0430\u0431\u043b\u044e\u0434\u0430\u0442\u0435\u043b\u044f" },
		{ "CS16_CrosshairGeometry", L"\u51e0\u4f55", L"\u0413\u0435\u043e\u043c\u0435\u0442\u0440\u0438\u044f" },
		{ "CS16_CrosshairBehavior", L"\u884c\u4e3a", L"\u041f\u043e\u0432\u0435\u0434\u0435\u043d\u0438\u0435" },
		{ "CS16_CrosshairPrecisionHint", L"\u65b9\u5411\u952e\uff1a\u6b65\u8fdb 0.1", L"\u0421\u0442\u0440\u0435\u043b\u043a\u0438: \u0448\u0430\u0433 0,1" },
		{ "CS16_CrosshairTestSpread", L"\u6d4b\u8bd5\u6269\u6563", L"\u041f\u0440\u043e\u0432\u0435\u0440\u043a\u0430 \u0440\u0430\u0437\u0431\u0440\u043e\u0441\u0430" },
		{ "CS16_CrosshairBaseSize", L"\u57fa\u7840\u5927\u5c0f", L"\u0411\u0430\u0437\u043e\u0432\u044b\u0439 \u0440\u0430\u0437\u043c\u0435\u0440" },
		{ "CS16_CrosshairShape", L"\u5f62\u72b6", L"\u0424\u043e\u0440\u043c\u0430" },
		{ "CS16_CrosshairClassic", L"\u7ecf\u5178\u5341\u5b57", L"\u041a\u043b\u0430\u0441\u0441\u0438\u0447\u0435\u0441\u043a\u0438\u0439 \u043a\u0440\u0435\u0441\u0442" },
		{ "CS16_CrosshairT", L"T \u5f62", L"\u0422-\u043e\u0431\u0440\u0430\u0437\u043d\u044b\u0439" },
		{ "CS16_CrosshairX", L"X \u5f62", L"\u0425-\u043e\u0431\u0440\u0430\u0437\u043d\u044b\u0439" },
		{ "CS16_CrosshairDotOnly", L"\u5706\u70b9", L"\u0422\u043e\u0447\u043a\u0430" },
		{ "CS16_CrosshairCircle", L"\u5706\u73af", L"\u041a\u043e\u043b\u044c\u0446\u043e" },
		{ "CS16_CrosshairBrackets", L"\u62ec\u53f7", L"\u0421\u043a\u043e\u0431\u043a\u0438" },
		{ "CS16_CrosshairLength", L"\u81c2\u957f (%)", L"\u0414\u043b\u0438\u043d\u0430 \u043b\u0438\u043d\u0438\u0439 (%)" },
		{ "CS16_CrosshairGap", L"\u95f4\u9699\u504f\u79fb", L"\u0421\u043c\u0435\u0449\u0435\u043d\u0438\u0435 \u0437\u0430\u0437\u043e\u0440\u0430" },
		{ "CS16_CrosshairThickness", L"\u7ebf\u6761\u7c97\u7ec6", L"\u0422\u043e\u043b\u0449\u0438\u043d\u0430 \u043b\u0438\u043d\u0438\u0439" },
		{ "CS16_CrosshairHorizontal", L"\u6c34\u5e73\u957f\u5ea6 (%)", L"\u0413\u043e\u0440\u0438\u0437\u043e\u043d\u0442\u0430\u043b\u044c (%)" },
		{ "CS16_CrosshairVertical", L"\u5782\u76f4\u957f\u5ea6 (%)", L"\u0412\u0435\u0440\u0442\u0438\u043a\u0430\u043b\u044c (%)" },
		{ "CS16_CrosshairDot", L"\u4e2d\u5fc3\u70b9\u5927\u5c0f", L"\u0420\u0430\u0437\u043c\u0435\u0440 \u0442\u043e\u0447\u043a\u0438" },
		{ "CS16_CrosshairRing", L"\u5706\u73af\u534a\u5f84", L"\u0420\u0430\u0434\u0438\u0443\u0441 \u043a\u043e\u043b\u044c\u0446\u0430" },
		{ "CS16_CrosshairOpacity", L"\u4e0d\u900f\u660e\u5ea6 (%)", L"\u041d\u0435\u043f\u0440\u043e\u0437\u0440\u0430\u0447\u043d\u043e\u0441\u0442\u044c (%)" },
		{ "CS16_CrosshairOutline", L"\u63cf\u8fb9\u7c97\u7ec6", L"\u0422\u043e\u043b\u0449\u0438\u043d\u0430 \u043e\u0431\u0432\u043e\u0434\u043a\u0438" },
		{ "CS16_CrosshairOutlineOpacity", L"\u63cf\u8fb9\u4e0d\u900f\u660e\u5ea6 (%)", L"\u042f\u0440\u043a\u043e\u0441\u0442\u044c \u043e\u0431\u0432\u043e\u0434\u043a\u0438 (%)" },
		{ "CS16_CrosshairOutlineColor", L"\u63cf\u8fb9\u989c\u8272 RGB", L"\u0426\u0432\u0435\u0442 \u043e\u0431\u0432\u043e\u0434\u043a\u0438 RGB" },
		{ "CS16_CrosshairSpread", L"\u6269\u6563\u54cd\u5e94 (%)", L"\u0420\u0435\u0430\u043a\u0446\u0438\u044f \u043d\u0430 \u0440\u0430\u0437\u0431\u0440\u043e\u0441 (%)" },
		{ "CS16_RadarGeneral", L"\u901a\u7528", L"\u041e\u0441\u043d\u043e\u0432\u043d\u043e\u0435" },
		{ "CS16_RadarAppearance", L"\u5916\u89c2", L"\u0412\u043d\u0435\u0448\u043d\u0438\u0439 \u0432\u0438\u0434" },
		{ "CS16_RadarMarkers", L"\u6807\u8bb0", L"\u041c\u0435\u0442\u043a\u0438" },
		{ "CS16_RadarMarkerSize", L"\u73a9\u5bb6\u6807\u8bb0", L"\u041c\u0435\u0442\u043a\u0438 \u0438\u0433\u0440\u043e\u043a\u043e\u0432" },
		{ "CS16_RadarSelfSize", L"\u6211\u7684\u7bad\u5934", L"\u041c\u043e\u044f \u0441\u0442\u0440\u0435\u043b\u043a\u0430" },
		{ "CS16_RadarEdgeSize", L"\u8fb9\u7f18\u7bad\u5934", L"\u0421\u0442\u0440\u0435\u043b\u043a\u0438 \u043a\u0440\u0430\u044f" },
		{ "CS16_RadarTColor", L"\u6050\u6016\u5206\u5b50", L"\u0422\u0435\u0440\u0440\u043e\u0440\u0438\u0441\u0442\u044b" },
		{ "CS16_RadarCTColor", L"\u53cd\u6050\u7cbe\u82f1", L"\u0421\u043f\u0435\u0446\u043d\u0430\u0437" },
		{ "CS16_RadarEnemyColor", L"\u654c\u4eba", L"\u041f\u0440\u043e\u0442\u0438\u0432\u043d\u0438\u043a\u0438" },
		{ "CS16_RadarSelfColor", L"\u6211\u7684\u7bad\u5934\u989c\u8272", L"\u0426\u0432\u0435\u0442 \u043c\u043e\u0435\u0439 \u0441\u0442\u0440\u0435\u043b\u043a\u0438" },
		{ "CS16_RadarSize", L"\u5927\u5c0f", L"\u0420\u0430\u0437\u043c\u0435\u0440" },
		{ "CS16_RadarOpacity", L"\u4e0d\u900f\u660e\u5ea6", L"\u041d\u0435\u043f\u0440\u043e\u0437\u0440\u0430\u0447\u043d\u043e\u0441\u0442\u044c" },
		{ "CS16_RadarRange", L"\u8303\u56f4", L"\u0414\u0430\u043b\u044c\u043d\u043e\u0441\u0442\u044c" },
		{ "VAC_ConnectingToSecureServer", L"\u6b63\u5728\u8fde\u63a5 VAC \u4fdd\u62a4\u7684\u670d\u52a1\u5668\u3002", L"\u041f\u043e\u0434\u043a\u043b\u044e\u0447\u0435\u043d\u0438\u0435 \u043a \u0441\u0435\u0440\u0432\u0435\u0440\u0443 \u0441 \u0437\u0430\u0449\u0438\u0442\u043e\u0439 VAC." },
		{ "VAC_ConnectionRefusedTitle", L"\u8fde\u63a5\u88ab\u62d2\u7edd", L"\u0412 \u043f\u043e\u0434\u043a\u043b\u044e\u0447\u0435\u043d\u0438\u0438 \u043e\u0442\u043a\u0430\u0437\u0430\u043d\u043e" },
		{ "VAC_ConnectionRefusedDetail", L"VAC \u5df2\u62d2\u7edd\u8be5\u8fde\u63a5\u3002", L"\u0421\u0438\u0441\u0442\u0435\u043c\u0430 VAC \u043e\u0442\u043a\u043b\u043e\u043d\u0438\u043b\u0430 \u043f\u043e\u0434\u043a\u043b\u044e\u0447\u0435\u043d\u0438\u0435." },
		{ "VAC_ConnectionLostReason", L"\u4e0e Steam \u7684\u8fde\u63a5\u5df2\u4e22\u5931\u3002", L"\u0421\u043e\u0435\u0434\u0438\u043d\u0435\u043d\u0438\u0435 \u0441\u043e Steam \u043f\u043e\u0442\u0435\u0440\u044f\u043d\u043e." },
		{ "VAC_LoggedInElsewhereReason", L"\u4f60\u7684 Steam \u8d26\u53f7\u5df2\u5728\u5176\u4ed6\u5730\u65b9\u767b\u5f55\u3002", L"\u0412 \u0432\u0430\u0448 \u0430\u043a\u043a\u0430\u0443\u043d\u0442 Steam \u0432\u043e\u0448\u043b\u0438 \u043d\u0430 \u0434\u0440\u0443\u0433\u043e\u043c \u0443\u0441\u0442\u0440\u043e\u0439\u0441\u0442\u0432\u0435." },
		{ "Steam_ValidLoginRequired", L"\u767b\u5f55 Steam \u624d\u80fd\u8fde\u63a5\u6b64\u670d\u52a1\u5668\u3002", L"\u0414\u043b\u044f \u043f\u043e\u0434\u043a\u043b\u044e\u0447\u0435\u043d\u0438\u044f \u043a \u0441\u0435\u0440\u0432\u0435\u0440\u0443 \u0432\u043e\u0439\u0434\u0438\u0442\u0435 \u0432 Steam." },
		{ "VAC_ConnectionIssuesSupportSite", L"Steam \u652f\u6301", L"\u041f\u043e\u0434\u0434\u0435\u0440\u0436\u043a\u0430 Steam" },
		{ "CS16_DownloadComplete", L"\u4e0b\u8f7d\u5b8c\u6210", L"\u0417\u0430\u0433\u0440\u0443\u0437\u043a\u0430 \u0437\u0430\u0432\u0435\u0440\u0448\u0435\u043d\u0430" },
	};
	for ( const auto& entry : loadingText )
	{
		if ( !vgui2::localize()->Find( entry.token ) || russian )
			vgui2::localize()->AddString( entry.token, const_cast<wchar_t*>( russian ? entry.russian : entry.english ), "GameUI" );
	}
	// task bar - needs to be first thing created
	g_pTaskbar = new CTaskbar( staticPanel, "TaskBar" );
	g_pTaskbar->SetVisible( false );
// FOR SRC
//	vgui::surface()->SetWorkspaceInsets( 0, 0, 0, g_pTaskbar->GetTall() );

	// Start loading tracker
	if ( m_szPlatformDir[0] )
	{
		vgui2::ivgui()->DPrintf2( "Initializing platform...\n" );
		// open a mutex
		Sys_SetLastError( 0 );
#ifdef _WIN32
		// primary mutex is the platform.exe name
		char platformPath[sizeof( m_szPlatformDir ) + 32];
		sprintf( platformPath, "%splatform.exe", m_szPlatformDir );
		for ( char* cursor = platformPath; *cursor; ++cursor )
		{
			*cursor = (char)tolower( *cursor );
			if ( *cursor == '\\' )
				*cursor = '/';
		}
		g_hMutex = Sys_CreateMutex( "ValvePlatformUIMutex" );
		g_hWaitMutex = Sys_CreateMutex( "ValvePlatformWaitMutex" );
		if ( g_hMutex && g_hWaitMutex && Sys_GetLastError() != ERROR_INVALID_HANDLE )
		{
			unsigned int result = Sys_WaitForSingleObject( g_hMutex, 0 );
			if ( result != WAIT_OBJECT_0 && result != WAIT_ABANDONED )
			{
				result = Sys_WaitForSingleObject( g_hWaitMutex, 0 );
				if ( result == WAIT_OBJECT_0 || result == WAIT_ABANDONED )
					Sys_EnumWindows( (void*)EnumFunc, 1 );
				m_flRetryPlatformReleaseMessageTime = (float)( vgui2::system()->GetCurrentTime() + 2.0 );
			}
			m_bTryingToLoadTracker = true;
		}
		else
		{
			if ( g_hMutex )
				Sys_ReleaseMutex( g_hMutex );
			if ( g_hWaitMutex )
				Sys_ReleaseMutex( g_hWaitMutex );
			g_hMutex = NULL;
			g_hWaitMutex = NULL;
			vgui2::ivgui()->DPrintf2( "Tracker Error: Could not access Tracker, bad mutex\n" );
			return;
		}
#else
		m_bTryingToLoadTracker = true;
#endif
	// now we are set up to check every frame to see if we can Start tracker
	}
	staticPanel->SetBackgroundRenderState( CBasePanel::BACKGROUND_DESKTOPIMAGE );
	engine->pfnClientCmd( "mp3 loop media/gamestartup.mp3\n" );
}

//-----------------------------------------------------------------------------
// Purpose: Called to Shutdown the game UI system
//-----------------------------------------------------------------------------
void CGameUI::Shutdown()
{
	// notify all the modules of Shutdown
	g_VModuleLoader.ShutdownPlatformModules();
	// unload the modules them from memory
	g_VModuleLoader.UnloadPlatformModules();
	// free mod info
	ModInfo()->FreeModInfo();
#ifdef _WIN32
	if ( g_hMutex )
		Sys_ReleaseMutex( g_hMutex );
	if ( g_hWaitMutex )
		Sys_ReleaseMutex( g_hWaitMutex );
#endif
}

//-----------------------------------------------------------------------------
// Purpose: paints all the vgui elements
//-----------------------------------------------------------------------------
void CGameUI::RunFrame()
{
	// resize the background panel to the screen size
	int wide, tall;
	vgui2::surface()->GetScreenSize( wide, tall );
	staticPanel->SetSize( wide, tall );
	// Run frames
	g_VModuleLoader.RunFrame();
	if ( g_pTaskbar )
		g_pTaskbar->RunFrame();
	bool loadPlatform = m_bTryingToLoadTracker;
#ifdef _WIN32
	loadPlatform = loadPlatform && g_hMutex && g_hWaitMutex;
	if ( loadPlatform )
	{
		// try and load tracker
		unsigned int result = Sys_WaitForSingleObject( g_hMutex, 0 );
		loadPlatform = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
		if ( !loadPlatform && vgui2::system()->GetFrameTime() > m_flRetryPlatformReleaseMessageTime )
		{
			Sys_EnumWindows( (void*)EnumFunc, 1 );
			m_flRetryPlatformReleaseMessageTime = (float)( vgui2::system()->GetFrameTime() + 5.0 );
		}
	}
#endif
	if ( loadPlatform )
	{
		m_bTryingToLoadTracker = false;
		m_flRetryPlatformReleaseMessageTime = 0;
		g_VModuleLoader.LoadPlatformModules( m_FactoryList, m_iNumFactories, false );
		// get our own interfaces
		for ( int i = 0; i < g_VModuleLoader.GetModuleCount(); ++i )
		{
			if ( !g_pFriendsUser && g_VModuleLoader.GetModuleFactory( i ) )
			{
				CreateInterfaceFn factory = g_VModuleLoader.GetModuleFactory( i );
				g_pFriendsUser = (IFriendsUser*)factory( "FriendsUser001", NULL );
			}
		}
#ifdef _WIN32
		Sys_ReleaseMutex( g_hWaitMutex );
#else
		Sys_ReleaseMutex( 0 );
#endif
		KeyValues* message = new KeyValues( "ActiveGameName" );
		message->SetString( "name", engine->pfnGetGameDirectory() );
		message->SetInt( "type", 1 );
		message->SetInt( "appid", engine->pfnGetAppID() );
		message->SetString( "game", ModInfo()->GetGameDescription() );
		g_VModuleLoader.PostMessageToAllModules( message );
		if ( m_iGameIP )
		{
			message = new KeyValues( "ConnectedToGame" );
			message->SetInt( "ip", m_iGameIP );
			message->SetInt( "connectionport", m_iGamePort );
			message->SetInt( "queryport", m_iGamePort );
			g_VModuleLoader.PostMessageToAllModules( message );
		}
	}
	if ( vgui2::surface()->GetModalPanel() )
		vgui2::surface()->PaintTraverse( staticPanel->GetVPanel() );
}

//-----------------------------------------------------------------------------
// Purpose: Activate the game UI
//-----------------------------------------------------------------------------
int CGameUI::ActivateGameUI()
{
	if ( IsGameUIActive() )
		return 1;
	m_bActivatedUI = true;
//	TRACE_FUNCTION("CGameUI::ActivateGameUI");

	// hide/show the main panel to Activate all game ui
	staticPanel->SetVisible( true );
	g_pTaskbar->SetVisible( true );
	engine->pfnClientCmd( "inputset_menu" );
	engine->pfnClientCmd( "setpause" );
	if ( g_pTaskbar )
		g_pTaskbar->OnGameUIActivated();
	engine->pfnClientCmd( "richpresence_update\n" );
	// return that things have been handled
	return 1;
}

//-----------------------------------------------------------------------------
// Purpose: Activate the demo player UI
//-----------------------------------------------------------------------------
int CGameUI::ActivateDemoUI()
{
	if ( !g_pTaskbar )
		return 0;
	g_pTaskbar->OnOpenDemoDialog();
	return 1;
}

//-----------------------------------------------------------------------------
// Purpose: returns 1 on the game UI having exclusive input, false otherwise
//-----------------------------------------------------------------------------
int CGameUI::HasExclusiveInput()
{
	return IsGameUIActive();
}

bool CGameUI::IsGameUIActive()
{
	return m_bActivatedUI && staticPanel->IsVisible();
}

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
void CGameUI::StartProgressBar( const char* progressType, int steps )
{
//	TRACE_FUNCTION("CGameUI::StartProgressBar");
	if ( !g_hLoadingDialog.Get() )
		g_hLoadingDialog = new CLoadingDialog( staticPanel );
	// close the start menu
	staticPanel->SetBackgroundRenderState( CBasePanel::BACKGROUND_LOADING );
	m_pszCurrentProgressType = progressType;
	if ( m_flProgressStartTime < 0.001f )
		m_flProgressStartTime = (float)vgui2::system()->GetCurrentTime();
	// open a loading dialog
	g_hLoadingDialog->SetProgressRange( 0, steps );
	g_hLoadingDialog->SetProgressPoint( 0 );
	g_hLoadingDialog->DisplayProgressBar( progressType, "invalid" );
	if ( progressType && ( !strnicmp( progressType, "http://", 7 ) || !strnicmp( progressType, "https://", 8 ) ) )
		g_hLoadingDialog->SwitchToHttpDownloadDialog( progressType );
}

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
int CGameUI::ContinueProgressBar( int point, float )
{
	if ( !g_hLoadingDialog.Get() )
		return 0;
	g_hLoadingDialog->SetProgressPoint( point );
	return 1;
}

//-----------------------------------------------------------------------------
// Purpose: stops progress bar, displays error if necessary
//-----------------------------------------------------------------------------
void CGameUI::StopProgressBar( bool error, const char* failureReason, const char* extendedReason )
{
	if ( !g_hLoadingDialog.Get() && error )
		g_hLoadingDialog = new CLoadingDialog( staticPanel );
	if ( g_hLoadingDialog.Get() )
	{
		if ( error )
		{
			// turn the dialog to error display mode
			g_hLoadingDialog->DisplayGenericError( failureReason, extendedReason );
		}
		else
		{
			// close loading dialog
			g_hLoadingDialog->Close();
			g_hLoadingDialog = NULL;
		}
		// stop drawing loading screen
		staticPanel->SetBackgroundRenderState( CBasePanel::BACKGROUND_DESKTOPIMAGE );
	}
}

//-----------------------------------------------------------------------------
// Purpose: sets loading info text
//-----------------------------------------------------------------------------
int CGameUI::SetProgressBarStatusText( const char* statusText )
{
	if ( !g_hLoadingDialog.Get() )
		return 0;
	g_hLoadingDialog->SetStatusText( statusText );
	return 1;
}

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
void CGameUI::SetSecondaryProgressBar( float progress )
{
	if ( g_hLoadingDialog.Get() )
		g_hLoadingDialog->SetSecondaryProgress( progress );
}

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
void CGameUI::SetSecondaryProgressBarText( const char* statusText )
{
	if ( g_hLoadingDialog.Get() )
		g_hLoadingDialog->SetSecondaryProgressText( statusText );
}

void CGameUI::OnDisconnectFromServer( int failureCode, const char* username )
{
	DisconnectFromServer();
	switch ( failureCode )
	{
	case STEAMLOGINFAILURE_NOSTEAMLOGIN:
		if ( g_hLoadingDialog.Get() )
			g_hLoadingDialog->DisplayNoSteamConnectionError();
		break;
	case STEAMLOGINFAILURE_VACBANNED:
		if ( g_hLoadingDialog.Get() )
			g_hLoadingDialog->DisplayVACBannedError();
		break;
	case STEAMLOGINFAILURE_BADTICKET:
	case STEAMLOGINFAILURE_LOGGED_IN_ELSEWHERE:
	case STEAMLOGINFAILURE_CONNECTIONLOST:
	case STEAMLOGINFAILURE_NOCONNECTION:
		if ( g_hLoadingDialog.Get() )
			g_hLoadingDialog->DisplaySteamConnectionError( username, (ESteamLoginFailure)failureCode );
		break;
	default:
		break;
	}
}

void CGameUI::ConnectToServer( const char* game, int address, int port )
{
	if ( TheCareerGame && TheCareerGame->IsPlayingMatch() )
	{
		baseuifuncs->ActivateGameUI();
		StartProgressBar( "CareerPause", 1 );
		staticPanel->SetBackgroundRenderState( CBasePanel::BACKGROUND_CAREERLOAD );
		ContinueProgressBar( 1, 100.0f );
		SetProgressBarStatusText( "#Career_Start" );
		g_hLoadingDialog->SwitchToPausedCareerDialog();
		TheCareerGame->FinishMatchStart();
	}
	else
	{
		if ( stricmp( game, "valve" ) )
			engine->pfnClientCmd( "mp3 stop\n" );
		char command[128];
		char cvarName[] = "ui_cmd_on_connect";
		strncpy( command, engine->pfnGetCvarString( cvarName ), sizeof( command ) );
		command[sizeof( command ) - 1] = 0;
		if ( strlen( command ) > 2 )
		{
			engine->pfnClientCmd( command );
			engine->pfnClientCmd( "ui_cmd_on_connect 0\n" );
		}
		//engine->pfnClientCmd("mp3 stop\n");
		// SRC version
//	engine->ClientCmd("stop\n");
		baseuifuncs->HideGameUI();
	}
	m_iGameIP = address;
	m_iGamePort = port;
	KeyValues* message = new KeyValues( "ConnectedToGame" );
	message->SetInt( "ip", m_iGameIP );
	message->SetInt( "connectionport", m_iGamePort );
	message->SetInt( "queryport", m_iGamePort );
	g_VModuleLoader.PostMessageToAllModules( message );
}

void CGameUI::HideGameUI()
{
//	TRACE_FUNCTION("CGameUI::HideGameUI");
	// we can't hide the UI if we're not in a level
	const char* level = engine->pfnGetLevelName();
	if ( level && level[0] )
	{
		//show both the background panel and the taskbar 
		staticPanel->SetVisible( false );
		g_pTaskbar->OnHide();
		engine->pfnClientCmd( "inputset_game" );
		if ( !TheCareerGame || !TheCareerGame->IsPlayingMatch() || TheCareerGame->CanUnpause() )
			engine->pfnClientCmd( "unpause" );
		engine->pfnClientCmd( "hideconsole" );
	}
	engine->pfnClientCmd( "richpresence_update\n" );
}

//-----------------------------------------------------------------------------
// Purpose: activates the loading dialog on level load start
//-----------------------------------------------------------------------------
void CGameUI::LoadingStarted( const char* resourceType, const char* resourceName )
{
	KeyValues* message = new KeyValues( "LoadingStarted", "type", resourceType, "name", resourceName );
	g_VModuleLoader.PostMessageToAllModules( message );
	staticPanel->SetBackgroundRenderState( !stricmp( resourceType, "transition" ) ?
			CBasePanel::BACKGROUND_LOADINGTRANSITION : CBasePanel::BACKGROUND_LOADING );
}

//-----------------------------------------------------------------------------
// Purpose: closes any level load dialog
//-----------------------------------------------------------------------------
void CGameUI::LoadingFinished( const char* resourceType, const char* resourceName )
{
	KeyValues* message = new KeyValues( "LoadingFinished", "type", resourceType, "name", resourceName );
	g_VModuleLoader.PostMessageToAllModules( message );
	// stop drawing loading screen
	staticPanel->SetBackgroundRenderState( CBasePanel::BACKGROUND_DESKTOPIMAGE );
	baseuifuncs->HideGameUI();
}

//-----------------------------------------------------------------------------
// Purpose: Called when the game disconnects from a server
//-----------------------------------------------------------------------------
void CGameUI::DisconnectFromServer()
{
	ActivateGameUI();
	m_iGameIP = 0;
	m_iGamePort = 0;
	g_VModuleLoader.PostMessageToAllModules( new KeyValues( "DisconnectedFromGame" ) );
}

void CGameUI::ValidateCDKey( bool, bool )
{
}

bool CGameUI::FindPlatformDirectory( char* platformDir, int bufferSize )
{
	strncpy( platformDir, "platform", bufferSize );
	return true;
}

void CGameUI::FinishCareerLoad()
{
	engine->pfnClientCmd( "mp3 stop\n" );
	engine->pfnClientCmd( "_careeraudio\n" );
	baseuifuncs->HideGameUI();
	staticPanel->SetBackgroundRenderState( CBasePanel::BACKGROUND_DESKTOPIMAGE );
}

void CGameUI::SetIsRunningOnSteamDeck( bool running )
{
	m_bIsRunningOnDeck = running;
}

bool CGameUI::IsRunningOnSteamDeck() const
{
	return m_bIsRunningOnDeck;
}
