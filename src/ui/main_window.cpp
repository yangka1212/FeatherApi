#include "ui/main_window.h"
#include "ui/dpi.h"
#include "ui/drawing.h"
#include "ui/button_style.h"
#include "ui/environment_page.h"
#include "ui/response/response_search.h"
#include "ui/sidebar_tree.h"
#include "ui/ui_helpers.h"
#include "ui/editor/code_editor.h"
#include "domain/interaction_state.h"
#include "application/openapi_import.h"
#include "ui/openapi_download.h"
#include "application/request_operations.h"
#include "application/url_query.h"
#include "infrastructure/http_client.h"
#include "json/json.h"
#include "platform/encoding.h"
#include "platform/identity.h"
#include "resources.h"

#include <commctrl.h>
#include <commdlg.h>
#include <richedit.h>
#include <shlwapi.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>


using std::string;
using std::wstring;
using codeEditor::jsonValueSelection;

namespace {
using namespace ui::theme;
using ui::drawing::drawBufferedItem;

enum : int {
    IDC_SEARCH=100,IDC_ADD_FOLDER,IDC_TREE,IDC_REQUEST_TABS,IDC_METHOD,IDC_URL,IDC_SAVE,IDC_SAVE_MORE,
    IDC_SEND,IDC_CANCEL,IDC_EDITOR_TABS,IDC_KV_LIST,IDC_ADD_ROW,IDC_DELETE_ROW,IDC_BODY_TYPE,
    IDC_FORMAT,IDC_COMPRESS,IDC_BODY,IDC_VALIDATION,IDC_SUMMARY,
    IDC_RESPONSE_TABS,IDC_RESPONSE_BODY,IDC_RESPONSE_HEADERS,IDC_RESPONSE_FIND_PANEL,IDC_RESPONSE_FIND_EDIT,IDC_RESPONSE_FIND_PREV,IDC_RESPONSE_FIND_NEXT,IDC_RESPONSE_FIND_CLOSE,IDC_BODY_NONE,IDC_EMPTY_TITLE,IDC_EMPTY_HELP,IDC_SIDEBAR_DIVIDER,IDC_TAB_OVERFLOW,
    IDC_RESPONSE_MODE,IDC_RESPONSE_FIND,IDC_FIND_STATUS,IDC_RESPONSE_MODE_DIVIDER,IDC_EMPTY_NEW_REQUEST,
    IDC_SEARCH_EMPTY,IDC_CLEAR_SEARCH,IDC_ENVIRONMENT,IDC_ENVIRONMENT_MENU,IDC_URL_HOST,
    IDC_CACHED_RESPONSE,IDC_PROMPT_EDIT=900,IDC_URL_FRAME,IDC_SEARCH_FRAME,
    IDM_FOLDER_ADD_REQUEST=1000,IDM_FOLDER_ADD_CHILD,IDM_FOLDER_IMPORT,IDM_FOLDER_RENAME,IDM_FOLDER_DELETE,
    IDM_REQUEST_OPEN,IDM_REQUEST_RENAME,IDM_REQUEST_DUPLICATE,IDM_REQUEST_MOVE,IDM_REQUEST_DELETE,
    IDM_SAVE_CASE,IDM_CASE_DELETE,
    IDM_TAB_CLOSE_ALL,IDM_TAB_CLOSE_OTHERS,IDM_TAB_CLOSE_LEFT,IDM_TAB_CLOSE_RIGHT,IDM_CANCEL_IMPORT,
    IDM_SAVE_ALL
};
constexpr UINT WM_HTTP_DONE=WM_APP+1;
constexpr UINT WM_SEARCH_CLEARED=WM_APP+2;
constexpr UINT WM_IMPORT_DONE=WM_APP+3;
constexpr UINT WM_EDIT_ENTRY_CELL=WM_APP+4;
constexpr UINT WM_UPDATE_TAB_OVERFLOW=WM_APP+5;
constexpr UINT WM_READ_DONE=WM_APP+6;
constexpr UINT_PTR SAVE_FEEDBACK_TIMER=1;
constexpr UINT_PTR REQUEST_TIMER=2;
constexpr UINT_PTR DIRTY_TIMER=3;
constexpr UINT_PTR FIND_WRAP_TIMER=4;
constexpr UINT_PTR BODY_STYLE_TIMER=5;
constexpr UINT_PTR JSON_RECHECK_TIMER=6;
constexpr UINT_PTR SIDEBAR_SEARCH_TIMER=7;
constexpr UINT_PTR RESPONSE_FIND_TIMER=8;
constexpr UINT_PTR SAVE_CHECK_TIMER=9;
constexpr UINT_PTR READ_CHECK_TIMER=10;
constexpr size_t STYLE_LIMIT=32*1024;
constexpr size_t FIND_DELAY_THRESHOLD=256*1024;
constexpr size_t RESPONSE_CHUNK=128*1024; // UTF-16 code units per idle pass
constexpr size_t RESPONSE_EDIT_LIMIT=2*JsonExpandedByteLimit; // includes CRLF expansion
constexpr std::wstring_view TRUNCATED_SUMMARY=L" · 响应已截断";
wstring gRenderedSearch;
bool gSearchComposing=false;
enum class JsonCheck { None, Send, Format, Compress };
struct TabState {
    ApiRequest* request=nullptr;
    ApiRequestCase* requestCase=nullptr;
    std::unique_ptr<ApiRequest> caseSnapshot;
    std::atomic<bool> cancel=false;
    std::atomic<HINTERNET> activeRequest=nullptr;
    std::atomic<bool> sending=false;
    std::atomic<bool> workerFinished=true;
    std::thread worker;
    ResponseBody responseBody;
    std::vector<KeyValueEntry> responseHeaders;
    wstring summary;
    // Each operation owns its diagnostic. An HTTP completion may arrive
    // after the user has edited the body or tried to save a newer draft.
    wstring validation, saveError, networkError;
    JsonCheck jsonCheck=JsonCheck::None;
    bool jsonRecheckPending=false;
    bool bodyPending=false;
    wstring responseSummary;
    std::unique_ptr<RequestSnapshot> responseRequest;
    bool oldResponse=false,rawView=false,findVisible=false,displayedDirty=false;
    unsigned statusCode=0;
    int editorPage=0,responsePage=0;
    wstring findQuery,findStatus;
    size_t findPosition=wstring::npos;
    DWORD selectionStart=0,selectionEnd=0;
    int firstVisibleLine=0,horizontalScroll=0;
    POINT responseScroll{};
    std::chrono::steady_clock::time_point started;
    void cancelNow(){cancel=true;HINTERNET handle=activeRequest.exchange(nullptr);if(handle)WinHttpCloseHandle(handle);}
    ~TabState(){cancelNow();if(worker.joinable())worker.join();}
};
struct HttpCompletion { std::shared_ptr<TabState> tab;HttpResult result;RequestSnapshot request; };
struct FolderChoice { ApiFolder* folder=nullptr;std::wstring label; };
struct FolderPickerContext { const std::vector<FolderChoice>* choices=nullptr;ApiFolder* selected=nullptr;bool accepted=false; };

MainWindowServices gServices{};
HINSTANCE gInstance{};
HMODULE gRichEditModule{};
HWND gWindow{},gSearchFrame{},gSearch{},gSearchEmpty{},gClearSearch{},gAddFolder{},gTree{},gSidebarDivider{},gRequestTabs{},gTabOverflow{},gMethod{},gUrlFrame{},gUrlHost{},gUrl{},gEnvironment{},gEnvironmentMenu{},gSave{},gSaveMore{},gSend{},gCancel{},gSaveTooltip{};
HWND gEditorTabs{},gKvList{},gBodyType{},gFormat{},gCompress{},gBody{},gValidation{};
HWND gSummary{},gResponseTabs{},gResponseBody{},gResponseHeaders{},gResponseFindPanel{},gResponseFindEdit{},gResponseFindPrev{},gResponseFindNext{},gResponseFindClose{},gBodyNone{},gEmptyTitle{},gEmptyHelp{},gEmptyNewRequest{};
HWND gResponseMode{},gResponseModeDivider{},gResponseFind{},gFindStatus{},gResponseToolbarHot{},gRequestToolbarHot{};
HFONT gUiFont{},gCodeFont{},gTitleFont{},gTreeFolderFont{},gTreeMethodFont{},gEntryTypeFont{};
HBRUSH gSidebarBrush{},gWhiteBrush{};
HBRUSH gAccentBrush{},gSelectedBrush{},gHoverBrush{},gBorderBrush{};
AppData gData;
WorkspaceContent gSavedContent;
WorkspaceLoad gWorkspaceLoad=WorkspaceLoad::Unreadable;
bool gEnvironmentsReady=false;
bool workspaceReady(WorkspaceLoad state=gWorkspaceLoad) {
    return state==WorkspaceLoad::Loaded||state==WorkspaceLoad::Missing;
}

// The window owns each result until the worker has exited. Notifications
// carry no pointers, so destroying the window can safely discard a late read.
template<class Result>
class WindowRead {
    std::thread worker_;
    std::atomic<bool> done_{false};
    Result result_{};
public:
    bool running() const { return worker_.joinable(); }
    bool ready() const { return done_; }
    template<class Read>
    bool start(Read read, Result input = {}) {
        if (running()) return false;
        result_ = std::move(input);
        try {
            worker_ = std::thread([this, window=gWindow, read=std::move(read)] {
                try { read(result_); }
                catch (...) {} // Leave the read in its initial failure state.
                done_ = true;
                PostMessageW(window, WM_READ_DONE, 0, 0);
            });
            // A full message queue can reject the notification. Keep a
            // low-frequency fallback on the window thread until completion.
            SetTimer(gWindow, READ_CHECK_TIMER, 250, nullptr);
            return true;
        } catch (const std::exception&) {
            result_ = {};
            return false;
        }
    }
    Result take() {
        if (running()) worker_.join();
        KillTimer(gWindow, READ_CHECK_TIMER);
        done_ = false;
        return std::exchange(result_, Result{});
    }
};
struct WorkspaceRead {
    WorkspaceLoad state=WorkspaceLoad::Unreadable;
    AppData data;
    WorkspaceContent baseline;
    bool environmentsReady=false, restoreFailed=false;
};
struct ResponseRead {
    std::weak_ptr<TabState> owner;
    ResponseBody body;
};
WindowRead<WorkspaceRead> gWorkspaceRead;
WindowRead<ResponseRead> gResponseRead;
bool gSaveFailed=false,gClosingPrompt=false;
std::vector<std::pair<UINT,WPARAM>> gDeferredCompletions;
std::weak_ptr<TabState> gDisplayedTab;
// The shared text control may still contain a previous tab's body while
// Params, Headers or a form is visible. Only its owner may read it back.
std::weak_ptr<TabState> gBodyOwner;
bool gBodyShowsNuls=false;
SidebarTree gSidebar;
std::vector<std::shared_ptr<TabState>> gTabs;
// Keep closed tabs owned by the UI thread until their HTTP workers have exited.
std::vector<std::shared_ptr<TabState>> gRetiredTabs;
int gSelectedTab=-1;
int gSelectedEntryRows[3]{-1,-1,-1};
ApiFolder* gSelectedFolder=nullptr;
NodeRef* gTreeSelection=nullptr;
int gEditorPage=0,gResponsePage=0;
int gEditorTabHot=-1,gResponseTabHot=-1;
int gRequestTabHot=-1,gRequestTabCloseHot=-1;
int gEntryHotRow=-1,gEntryHotColumn=-1;
bool gLoadingEditor=false,gLoadingEntryList=false;
bool gStylingBody=false,gBodyImeComposing=false;
ApiRequest* gDragRequest=nullptr;
ApiFolder* gDragTarget=nullptr;
HTREEITEM gDragHover=nullptr;
HWND gCellEditor=nullptr;
int gEditRow=-1,gEditColumn=-1;
int gFocusedEntryColumn=1;
bool gImeComposing=false;
bool gResizeSidebar=false,gResizePanels=false,gAddFolderHot=false;
HWND gDropdownHot{};
string gImportFolderId;
std::atomic<bool> gImportCancel=false;
bool gImporting=false;
wstring gSaveStatus=L"已保存";
std::thread gImportWorker;
std::atomic<HINTERNET> gImportRequest=nullptr;
bool gSelectingTree=false;
bool gRebuildingTree=false;
int gFirstVisibleTab=0,gPastVisibleTab=0,gTabClipWidth=0;
int gTabClipStart=0,gRequestTabContentWidth=0,gRequestTabViewportX=0,gRequestTabViewportWidth=0;

bool gResponseFindVisible=false;
wstring gResponseFindQuery;
size_t gResponseFindPosition=wstring::npos;
struct ResponseView {
    std::weak_ptr<TabState> owner;
    ResponseBody source,body;
    ResponseSearch search;
    std::optional<bool> validJson;
    wstring pendingText;
    size_t rendered=0;
    bool raw=false,plain=false,noticeShown=false;
    static bool needsNotice(const TabState& tab,const ResponseBody& loaded) {
        // The saved summary survives a retry, cancellation or a failed send.
        // Older cases already include the notice in their formatted column.
        const std::wstring_view summary=tab.responseSummary;
        return !tab.rawView && summary.size()>=TRUNCATED_SUMMARY.size() &&
               summary.substr(summary.size()-TRUNCATED_SUMMARY.size())==TRUNCATED_SUMMARY &&
               !loaded.hasFormatting();
    }
    bool matches(const std::shared_ptr<TabState>& tab) const {
        return owner.lock()==tab && source.sameSnapshot(tab->responseBody) &&
               noticeShown==needsNotice(*tab,body) &&
               (raw==tab->rawView || (plain && !body.hasFormatting()));
    }
    size_t bytes() const { return (raw ? body.raw() : body.formatted()).size(); }
    bool fitsTabCache() const {
        return bytes()<=2*1024*1024 && body.residentBytes()<=4*1024*1024;
    }
};
ResponseView gResponseView, gCachedView;
ResponseSearch& gResponseSearch=gResponseView.search;
HWND gCachedEditor{};
bool gFindPending=false;
HWND createResponseEditor(int id);
void cancelPendingFind() {
    if(gFindPending) KillTimer(gWindow,RESPONSE_FIND_TIMER);
    gFindPending=false;
}
void dropCachedView() {
    if(gCachedEditor) DestroyWindow(gCachedEditor);
    gCachedEditor=nullptr;
    gCachedView={};
}
bool gResponseFindWrapped=false;
UINT gDpi=96;
std::unordered_set<string> gExpandedRequests;

void commitCellEditor(bool save=true);
void closeTab(int index,bool confirm=true);
void closeTabRange(int contextIndex,int command);
void layout(int width,int height,int previousPanelHeight=-1);
void findInResponseBody(bool forward);
void showResponseFind(bool visible);
void refreshResponseFind(bool selectFirst);
void paintResponseMatches();
void layoutResponseFindControls();
void refreshRequestTabs();
void updateBodyAppearance();
void updateDirtyStatus();
void captureView();
void moveFocus(HWND from,bool backwards);

void setText(HWND control,const wstring& value){SetWindowTextW(control,value.c_str());}
wstring textOf(HWND control){int n=GetWindowTextLengthW(control);wstring value((size_t)n+1,L'\0');GetWindowTextW(control,value.data(),n+1);value.resize(n);return value;}
wstring responseToolbarText(const wstring& summary) {
    auto end=summary.rfind(L" ms");if(end==wstring::npos)return {};
    auto start=end;while(start>0&&summary[start-1]>=L'0'&&summary[start-1]<=L'9')--start;
    if(start==end)return {};
    auto last=summary.find_last_not_of(L" ",start-1);
    wstring outcome=start>0&&last!=wstring::npos?summary.substr(0,last+1)+L" · ":L"";
    return outcome+L"耗时 "+summary.substr(start,end+3-start);
}
wstring trimWide(wstring value){while(!value.empty()&&iswspace(value.front()))value.erase(value.begin());while(!value.empty()&&iswspace(value.back()))value.pop_back();return value;}
void applyFont(HWND control,HFONT font=nullptr){SendMessageW(control,WM_SETFONT,(WPARAM)(font?font:gUiFont),TRUE);}
void setVisible(HWND control,bool visible){ShowWindow(control,visible?SW_SHOW:SW_HIDE);}
std::shared_ptr<TabState> selectedTab(){return gSelectedTab>=0&&gSelectedTab<(int)gTabs.size()?gTabs[(size_t)gSelectedTab]:nullptr;}
void refreshValidation(const TabState& tab) {
    if (selectedTab().get() != &tab) return;
    // Show input errors first. Save and transport status also have their
    // own indicators and can regain this row once the draft is corrected.
    const auto& message = !tab.validation.empty() ? tab.validation :
                          !tab.saveError.empty() ? tab.saveError : tab.networkError;
    setText(gValidation, message);
    setVisible(gValidation, !message.empty());
    RECT client{};
    GetClientRect(gWindow, &client);
    layout(client.right, client.bottom);
}
void retireTab(const std::shared_ptr<TabState>& tab) {
    if(gCachedView.owner.lock()==tab)dropCachedView();
    if(gResponseView.owner.lock()==tab)gResponseView={};
    tab->cancelNow();
    if(tab->worker.joinable()){
        gRetiredTabs.push_back(tab);
        SetTimer(gWindow,REQUEST_TIMER,100,nullptr);
    }
}
void reapRetiredTabs() {
    for(auto it=gRetiredTabs.begin();it!=gRetiredTabs.end();){
        if(!(*it)->workerFinished){++it;continue;}
        if((*it)->worker.joinable())(*it)->worker.join();
        it=gRetiredTabs.erase(it);
    }
}
int px(int value){return MulDiv(value,(int)gDpi,96);}
int dip(int value){return MulDiv(value,96,(int)gDpi);}
void updateSearchFormatting() {
    if(!gSearch)return;
    RECT client{};GetClientRect(gSearch,&client);HDC dc=GetDC(gSearch);auto oldFont=(HFONT)SelectObject(dc,gUiFont);TEXTMETRICW metrics{};GetTextMetricsW(dc,&metrics);SelectObject(dc,oldFont);ReleaseDC(gSearch,dc);
    int clientRight=(int)client.right;int clientBottom=(int)client.bottom;int textHeight=(int)metrics.tmHeight+px(1);int top=std::max(0,(clientBottom-textHeight)/2);RECT formatting{px(28),top,std::max(px(29),clientRight-px(8)),std::min(clientBottom,top+textHeight)};
    SendMessageW(gSearch,EM_SETRECTNP,0,(LPARAM)&formatting);InvalidateRect(gSearch,nullptr,TRUE);
}
void recreateFonts() {
    if(gUiFont)DeleteObject(gUiFont);if(gCodeFont)DeleteObject(gCodeFont);if(gTitleFont)DeleteObject(gTitleFont);if(gTreeFolderFont)DeleteObject(gTreeFolderFont);if(gTreeMethodFont)DeleteObject(gTreeMethodFont);if(gEntryTypeFont)DeleteObject(gEntryTypeFont);
    gUiFont=ui::drawing::createFont(BODY_FONT,gDpi);
    gCodeFont=ui::drawing::createFont(CODE_FONT,gDpi);
    gTitleFont=ui::drawing::createFont(TITLE_FONT,gDpi);
    gTreeFolderFont=ui::drawing::createFont(STRONG_FONT,gDpi);
    gTreeMethodFont=ui::drawing::createFont(METHOD_FONT,gDpi);
    gEntryTypeFont=ui::drawing::createFont(TYPE_FONT,gDpi);
}
int fontTextHeight(HWND control,HFONT font) {
    HDC dc=GetDC(control);HGDIOBJ oldFont=SelectObject(dc,font);TEXTMETRICW metrics{};GetTextMetricsW(dc,&metrics);SelectObject(dc,oldFont);ReleaseDC(control,dc);return (int)metrics.tmHeight;
}
void updateUrlFormatting() {
    if(!gUrl)return;
    RECT client{};GetClientRect(gUrl,&client);int textHeight=fontTextHeight(gUrl,gCodeFont)+px(1);int top=std::max(0,((int)client.bottom-textHeight)/2);
    RECT formatting{0,top,(int)client.right,std::min((int)client.bottom,top+textHeight)};SendMessageW(gUrl,EM_SETRECTNP,0,(LPARAM)&formatting);InvalidateRect(gUrl,nullptr,FALSE);
}
void setSaveStatus(const wstring& value) {
    if(value==L"未保存"){SetTimer(gWindow,DIRTY_TIMER,120,nullptr);return;}
    gSaveStatus=value;if(gSave)InvalidateRect(gSave,nullptr,FALSE);
}
void showSaveFeedback(bool success) {
    if(!gSave||!gWindow)return;
    KillTimer(gWindow,SAVE_FEEDBACK_TIMER);
    setText(gSave,success?L"已保存":L"保存失败");
    InvalidateRect(gSave,nullptr,TRUE);
    if(success)SetTimer(gWindow,SAVE_FEEDBACK_TIMER,1600,nullptr);
}

bool tabDirty(const TabState& tab) {
    if (tab.bodyPending) return true;
    if (tab.requestCase) {
        const auto found = gSavedContent.cases.find(tab.requestCase->id);
        if (found == gSavedContent.cases.end()) return true;
        const auto& saved = found->second;
        if (!saved.request.matches(*tab.caseSnapshot) || saved.summary != toUtf8(tab.responseSummary) ||
            !sameEntries(saved.headers, tab.responseHeaders)) return true;
        // A fresh response stays dirty until the save compares it. Never
        // open SQLite from a tab refresh just to check for identical bytes.
        if (saved.responseBody.sameSnapshot(tab.responseBody)) return false;
        return saved.responseBody.pending() || tab.responseBody.pending() ||
               !(saved.responseBody == tab.responseBody);
    }
    const auto found = gSavedContent.requests.find(tab.request->id);
    return found == gSavedContent.requests.end() || !found->second.matches(*tab.request);
}

bool workspaceDirty() {
    for (const auto& tab : gTabs) if (tabDirty(*tab)) return true;
    return !gSavedContent.matches(gData);
}

void updateDirtyStatus() {
    bool anyDirty = false;
    bool changed = false;
    for (auto& tab : gTabs) {
        const bool dirty = tabDirty(*tab);
        anyDirty |= dirty;
        changed |= dirty != tab->displayedDirty;
        tab->displayedDirty = dirty;
    }
    // The dot is owner-drawn and never affects tab width.
    if (changed) InvalidateRect(gRequestTabs, nullptr, FALSE);
    gSaveStatus = gSaveFailed ? L"保存失败，请重试" :
                  (anyDirty || !gSavedContent.matches(gData) ? L"未保存" : L"已保存");
    const auto current = selectedTab();
    if ((current ? current->displayedDirty : anyDirty) && textOf(gSave) == L"已保存") {
        KillTimer(gWindow, SAVE_FEEDBACK_TIMER);
        setText(gSave, L"保存");
    }
    if(gSave)InvalidateRect(gSave,nullptr,FALSE);
}

// A modal prompt pumps messages. Apply completions only once the user has
// finished deciding what to do with the current snapshot.
struct SavePromptScope {
    SavePromptScope(){gClosingPrompt=true;}
    ~SavePromptScope(){
        gClosingPrompt=false;
        for(auto pending:gDeferredCompletions)PostMessageW(gWindow,pending.first,pending.second,0);
        gDeferredCompletions.clear();
    }
};
int askSaveChanges(const wstring& title,const wstring& message,bool exiting=false) {
    TASKDIALOG_BUTTON buttons[]={{IDYES,exiting?L"保存全部并退出":L"保存目标标签并关闭"},
        {IDNO,exiting?L"放弃修改并退出":L"放弃目标标签修改"},{IDCANCEL,L"取消"}};
    TASKDIALOGCONFIG config{};config.cbSize=sizeof(config);config.hwndParent=gWindow;
    config.dwFlags=TDF_ALLOW_DIALOG_CANCELLATION|TDF_POSITION_RELATIVE_TO_WINDOW;
    config.pszWindowTitle=L"FeatherApi";config.pszMainInstruction=title.c_str();config.pszContent=message.c_str();
    config.cButtons=3;config.pButtons=buttons;config.nDefaultButton=IDCANCEL;config.pszMainIcon=TD_WARNING_ICON;
    SavePromptScope promptScope;
    int choice=IDCANCEL;
    HRESULT result=gServices.showTaskDialog(&config,&choice,nullptr,nullptr);
    if(FAILED(result))choice=MessageBoxW(gWindow,(message+L"\r\n\r\n是："+buttons[0].pszButtonText+L"\r\n否：放弃修改\r\n取消：返回编辑").c_str(),title.c_str(),MB_YESNOCANCEL|MB_ICONWARNING|MB_DEFBUTTON3);
    return choice;
}

void fillRoundRect(HDC dc,const RECT& rect,COLORREF color,int diameter) {
    ui::drawing::roundedRect(dc,rect,color,color,px(diameter));
}

void drawFocusRing(HDC dc,const RECT& rect,int diameter=FOCUS_DIAMETER,COLORREF color=COLOR_ACCENT) {
    ui::drawing::focusRing(dc,rect,color,px(diameter),std::max(1,px(1)));
}

void drawFolderGlyph(HDC dc,RECT rect,bool open,bool module) {
    COLORREF color=module?COLOR_ACCENT:COLOR_SECONDARY;
    HBRUSH brush=CreateSolidBrush(color);HPEN pen=CreatePen(PS_SOLID,1,color);
    auto oldBrush=(HBRUSH)SelectObject(dc,brush);auto oldPen=(HPEN)SelectObject(dc,pen);
    if(module){
        POINT points[]={{rect.left+px(7),rect.top},{rect.right,rect.top+px(4)},{rect.right,rect.bottom-px(4)},{rect.left+px(7),rect.bottom},{rect.left,rect.bottom-px(4)},{rect.left,rect.top+px(4)}};
        Polygon(dc,points,6);
        HPEN detail=CreatePen(PS_SOLID,1,COLOR_SIDEBAR);SelectObject(dc,detail);
        MoveToEx(dc,rect.left+px(2),rect.top+px(5),nullptr);LineTo(dc,rect.left+px(7),rect.top+px(8));LineTo(dc,rect.right-px(2),rect.top+px(5));
        MoveToEx(dc,rect.left+px(7),rect.top+px(8),nullptr);LineTo(dc,rect.left+px(7),rect.bottom-px(2));
        SelectObject(dc,oldPen);DeleteObject(detail);oldPen=nullptr;
    }else{
        POINT folder[]={{rect.left,rect.top+px(3)},{rect.left+px(6),rect.top+px(3)},{rect.left+px(8),rect.top+px(5)},{rect.right,rect.top+px(5)},{rect.right-(open?px(2):0),rect.bottom},{rect.left,rect.bottom}};
        Polygon(dc,folder,6);
        if(open){
            HBRUSH background=CreateSolidBrush(COLOR_SIDEBAR);SelectObject(dc,background);
            POINT cut[]={{rect.left+px(2),rect.top+px(7)},{rect.right,rect.top+px(7)},{rect.right-px(3),rect.bottom},{rect.left,rect.bottom}};Polygon(dc,cut,4);
            SelectObject(dc,brush);DeleteObject(background);
        }
    }
    if(oldPen)SelectObject(dc,oldPen);SelectObject(dc,oldBrush);DeleteObject(pen);DeleteObject(brush);
}

int treeItemDepth(HTREEITEM item) {
    int depth=0;
    while((item=TreeView_GetParent(gTree,item))!=nullptr)++depth;
    return depth;
}

int treeItemContentLeft(HTREEITEM item) {
    constexpr int contentLeft=26;
    constexpr int levelIndent=20;
    return px(contentLeft+treeItemDepth(item)*levelIndent);
}

LRESULT drawTreeItem(const NMTVCUSTOMDRAW* draw) {
    if(draw->nmcd.dwDrawStage==CDDS_PREPAINT)return CDRF_NOTIFYITEMDRAW;
    if(draw->nmcd.dwDrawStage!=CDDS_ITEMPREPAINT)return CDRF_DODEFAULT;
    HTREEITEM item=(HTREEITEM)draw->nmcd.dwItemSpec;TVITEMW info{};info.mask=TVIF_PARAM|TVIF_STATE;info.stateMask=TVIS_EXPANDED;info.hItem=item;
    if(!TreeView_GetItem(gTree,&info))return CDRF_DODEFAULT;
    auto ref=(NodeRef*)info.lParam;if(!ref)return CDRF_DODEFAULT;
    RECT itemRect{};if(!TreeView_GetItemRect(gTree,item,&itemRect,FALSE))return CDRF_DODEFAULT;
    RECT client{};GetClientRect(gTree,&client);RECT paintRow{client.left,itemRect.top,client.right,itemRect.bottom};RECT row{px(2),itemRect.top+px(1),client.right-px(2),itemRect.bottom-px(1)};
    // Keep the update-region clip installed by the tree view.  Clearing it
    // here allowed a row repaint during live resize to draw outside the part
    // Windows was currently updating, leaving copies of the rounded selection
    // edge behind as the control grew and shrank.
    int savedDc=SaveDC(draw->nmcd.hdc);IntersectClipRect(draw->nmcd.hdc,paintRow.left,paintRow.top,paintRow.right,paintRow.bottom);
    bool folder=ref->kind==NodeRef::Kind::Folder;bool selected=(draw->nmcd.uItemState&CDIS_SELECTED)!=0;bool hot=(draw->nmcd.uItemState&CDIS_HOT)!=0;
    FillRect(draw->nmcd.hdc,&paintRow,gSidebarBrush);
    if(!folder&&(selected||hot)){
        fillRoundRect(draw->nmcd.hdc,row,selected?COLOR_SELECTED:COLOR_HOVER,TREE_ITEM_DIAMETER);
        if(selected){HBRUSH border=CreateSolidBrush(COLOR_SELECTED_BORDER);HRGN region=CreateRoundRectRgn(row.left,row.top,row.right,row.bottom,px(TREE_ITEM_DIAMETER),px(TREE_ITEM_DIAMETER));FrameRgn(draw->nmcd.hdc,region,border,1,1);DeleteObject(region);DeleteObject(border);}
    }
    SetBkMode(draw->nmcd.hdc,TRANSPARENT);int x=treeItemContentLeft(item);int center=(itemRect.top+itemRect.bottom)/2;
    bool hasChildren=TreeView_GetChild(gTree,item)!=nullptr;
    if(hasChildren){
        POINT arrow[3];bool expanded=(info.state&TVIS_EXPANDED)!=0;
        if(expanded){arrow[0]={x-px(15),center-px(3)};arrow[1]={x-px(7),center-px(3)};arrow[2]={x-px(11),center+px(2)};}
        else{arrow[0]={x-px(13),center-px(4)};arrow[1]={x-px(8),center};arrow[2]={x-px(13),center+px(4)};}
        HBRUSH arrowBrush=CreateSolidBrush(COLOR_SECONDARY);auto old=(HBRUSH)SelectObject(draw->nmcd.hdc,arrowBrush);Polygon(draw->nmcd.hdc,arrow,3);SelectObject(draw->nmcd.hdc,old);DeleteObject(arrowBrush);
    }
    RECT textRect{x,itemRect.top,client.right-px(10),itemRect.bottom};HFONT font=gUiFont;wstring text;
    if(folder){
        auto value=(ApiFolder*)ref->value;bool module=TreeView_GetParent(gTree,item)==nullptr;RECT glyph{textRect.left,center-px(7),textRect.left+px(15),center+px(7)};
        drawFolderGlyph(draw->nmcd.hdc,glyph,(info.state&TVIS_EXPANDED)!=0,module);textRect.left+=px(21);font=gTreeFolderFont;text=toWide(value->name);
        const bool importing=gImporting&&value->id==gImportFolderId;
        if(importing){
            const wchar_t* status=gImportCancel?L"正在取消…":L"正在导入…";
            RECT badge=textRect;
            badge.left=std::max(badge.left,badge.right-px(69));
            SetTextColor(draw->nmcd.hdc,COLOR_ACCENT);
            DrawTextW(draw->nmcd.hdc,status,-1,&badge,DT_SINGLELINE|DT_VCENTER|DT_RIGHT);
            textRect.right=badge.left-px(4);
        }
        auto old=(HFONT)SelectObject(draw->nmcd.hdc,font);SetTextColor(draw->nmcd.hdc,COLOR_PRIMARY);DrawTextW(draw->nmcd.hdc,text.c_str(),-1,&textRect,DT_SINGLELINE|DT_VCENTER|DT_LEFT|DT_END_ELLIPSIS);
        if(!module){SIZE nameSize{};GetTextExtentPoint32W(draw->nmcd.hdc,text.c_str(),(int)text.size(),&nameSize);RECT countRect=textRect;countRect.left=std::min(textRect.right,textRect.left+nameSize.cx+px(5));SelectObject(draw->nmcd.hdc,gUiFont);SetTextColor(draw->nmcd.hdc,COLOR_SECONDARY);wstring count=L"("+std::to_wstring(value->requests.size())+L")";DrawTextW(draw->nmcd.hdc,count.c_str(),-1,&countRect,DT_SINGLELINE|DT_VCENTER|DT_LEFT|DT_END_ELLIPSIS);}
        SelectObject(draw->nmcd.hdc,old);
    }else if(ref->kind==NodeRef::Kind::Request){
        auto request=(ApiRequest*)ref->value;wstring method=toWide(request->method);auto old=(HFONT)SelectObject(draw->nmcd.hdc,gTreeMethodFont);SetTextColor(draw->nmcd.hdc,COLOR_ACCENT);
        RECT methodRect=textRect;DrawTextW(draw->nmcd.hdc,method.c_str(),-1,&methodRect,DT_SINGLELINE|DT_VCENTER|DT_LEFT|DT_CALCRECT);methodRect.top=textRect.top;methodRect.bottom=textRect.bottom;DrawTextW(draw->nmcd.hdc,method.c_str(),-1,&methodRect,DT_SINGLELINE|DT_VCENTER|DT_LEFT);
        textRect.left=methodRect.right+px(10);SelectObject(draw->nmcd.hdc,gUiFont);
        text=toWide(request->name);
        if(!ref->searchHint.empty()){
            SIZE size{};GetTextExtentPoint32W(draw->nmcd.hdc,text.c_str(),(int)text.size(),&size);
            RECT hint=textRect;
            textRect.right=textRect.left+std::min<LONG>(size.cx,(hint.right-hint.left)/2);
            hint.left=textRect.right+px(6);
            SetTextColor(draw->nmcd.hdc,COLOR_SECONDARY);
            DrawTextW(draw->nmcd.hdc,ref->searchHint.c_str(),-1,&hint,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
        }
        SetTextColor(draw->nmcd.hdc,COLOR_PRIMARY);DrawTextW(draw->nmcd.hdc,text.c_str(),-1,&textRect,DT_SINGLELINE|DT_VCENTER|DT_LEFT|DT_END_ELLIPSIS|DT_NOPREFIX);SelectObject(draw->nmcd.hdc,old);
    }else{
        auto requestCase=(ApiRequestCase*)ref->value;SetTextColor(draw->nmcd.hdc,COLOR_CASE_MARKER);RECT diamond{textRect.left,center-px(4),textRect.left+px(8),center+px(4)};POINT points[]={{(diamond.left+diamond.right)/2,diamond.top},{diamond.right,(diamond.top+diamond.bottom)/2},{(diamond.left+diamond.right)/2,diamond.bottom},{diamond.left,(diamond.top+diamond.bottom)/2}};HBRUSH brush=CreateSolidBrush(COLOR_CASE_MARKER);auto oldBrush=(HBRUSH)SelectObject(draw->nmcd.hdc,brush);Polygon(draw->nmcd.hdc,points,4);SelectObject(draw->nmcd.hdc,oldBrush);DeleteObject(brush);
        textRect.left+=px(18);auto old=(HFONT)SelectObject(draw->nmcd.hdc,gUiFont);SetTextColor(draw->nmcd.hdc,COLOR_PRIMARY);text=toWide(requestCase->name);DrawTextW(draw->nmcd.hdc,text.c_str(),-1,&textRect,DT_SINGLELINE|DT_VCENTER|DT_LEFT|DT_END_ELLIPSIS);SelectObject(draw->nmcd.hdc,old);
    }
    RestoreDC(draw->nmcd.hdc,savedDc);return CDRF_SKIPDEFAULT;
}

void drawRequestSpinner(HDC dc,int x,int y,std::chrono::steady_clock::time_point started,
                        std::chrono::steady_clock::time_point now=std::chrono::steady_clock::now()) {
    int saved=SaveDC(dc);
    auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(now-started).count();
    int frame=(int)((elapsed/100)%8);
    constexpr POINT offsets[]={{0,-5},{4,-4},{5,0},{4,4},{0,5},{-4,4},{-5,0},{-4,-4}};
    // Leave a moving gap so rotation is visible even when shades look alike.
    SelectObject(dc,GetStockObject(NULL_PEN));
    auto brush=(HBRUSH)GetStockObject(DC_BRUSH);
    SelectObject(dc,brush);
    int fade=0;
    for(COLORREF color:SPINNER_TRAIL){
        int i=(frame+8-fade)%8;
        SetDCBrushColor(dc,color);
        int cx=x+px(offsets[i].x),cy=y+px(offsets[i].y),radius=px(fade==0?2:1);
        // GDI can leave a 3x3 ellipse empty with NULL_PEN at 100% and 125% DPI.
        if(radius==1){
            RECT dot{cx-1,cy-1,cx+1,cy+1};
            FillRect(dc,&dot,brush);
        }else Ellipse(dc,cx-radius,cy-radius,cx+radius+1,cy+radius+1);
        ++fade;
    }
    RestoreDC(dc,saved);
}

RECT requestTabCardRect(HWND tab,int index) {
    RECT rect{};TabCtrl_GetItemRect(tab,index,&rect);
    rect.left+=px(3);rect.right-=px(3);rect.top=px(5);rect.bottom=px(REQUEST_TAB_HEIGHT-5);
    return rect;
}

RECT requestTabCloseRect(HWND tab,int index) {
    RECT rect=requestTabCardRect(tab,index);int center=(rect.top+rect.bottom)/2;
    return {rect.right-px(27),center-px(11),rect.right-px(5),center+px(11)};
}

void paintRequestTabs(HWND tab,HDC dc) {
    RECT client{};GetClientRect(tab,&client);FillRect(dc,&client,gWhiteBrush);
    auto oldFont=(HFONT)SelectObject(dc,gUiFont);SetBkMode(dc,TRANSPARENT);
    int selected=TabCtrl_GetCurSel(tab);bool enabled=IsWindowEnabled(tab)!=FALSE;
    for(int index=gFirstVisibleTab;index<gPastVisibleTab&&index<(int)gTabs.size();++index){
        RECT card=requestTabCardRect(tab,index);if(!RectVisible(dc,&card))continue;
        bool active=index==selected,hot=enabled&&index==gRequestTabHot;
        if(active){
            fillRoundRect(dc,card,COLOR_TAB_ACTIVE,SMALL_DIAMETER);
            RECT accent{card.left,card.top,card.right,card.top+px(2)};
            FillRect(dc,&accent,gAccentBrush);
        }else if(hot)fillRoundRect(dc,card,COLOR_SIDEBAR,SMALL_DIAMETER);
        else if(index+1!=selected){
            RECT divider{card.right+px(2),card.top+px(9),card.right+px(3),card.bottom-px(9)};
            FillRect(dc,&divider,gBorderBrush);
        }
        const auto& state=*gTabs[(size_t)index];const auto& request=state.caseSnapshot?*state.caseSnapshot:*state.request;
        RECT close=requestTabCloseRect(tab,index);
        int center=(card.top+card.bottom)/2;
        wstring method=toWide(request.method);
        SelectObject(dc,gTreeMethodFont);SetTextColor(dc,methodStyle(method,!enabled).text);
        SIZE methodSize{};GetTextExtentPoint32W(dc,method.c_str(),(int)method.size(),&methodSize);
        int end=hot?close.left-px(3):card.right-px(8);
        int left=card.left+px(8);
        if(state.sending){drawRequestSpinner(dc,left+px(5),center,state.started);left+=px(15);}
        RECT prefix{left,card.top,std::min<LONG>(left+methodSize.cx,end),card.bottom};
        DrawTextW(dc,method.c_str(),-1,&prefix,DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);
        RECT name{prefix.right+px(5),card.top,end-(state.displayedDirty?px(8):0),card.bottom};
        SelectObject(dc,active?gTreeFolderFont:gUiFont);SetTextColor(dc,!enabled?COLOR_SECONDARY:(active?COLOR_PRIMARY:COLOR_TAB_TEXT));
        wstring title=toWide(request.name);DrawTextW(dc,title.c_str(),-1,&name,DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
        if(state.displayedDirty){RECT dot{end-px(4),center-px(2),end,center+px(2)};fillRoundRect(dc,dot,COLOR_ACCENT,4);}
        if(hot){
            bool closeHot=enabled&&index==gRequestTabCloseHot;
            if(closeHot)fillRoundRect(dc,close,COLOR_CLOSE_HOT,HOVER_DIAMETER);
            HPEN pen=CreatePen(PS_SOLID,px(1),closeHot?COLOR_PRIMARY:COLOR_CLOSE_ICON);auto oldPen=(HPEN)SelectObject(dc,pen);
            int x=(close.left+close.right)/2,y=(close.top+close.bottom)/2;
            MoveToEx(dc,x-px(3),y-px(3),nullptr);LineTo(dc,x+px(3)+1,y+px(3)+1);
            MoveToEx(dc,x+px(3),y-px(3),nullptr);LineTo(dc,x-px(3)-1,y+px(3)+1);
            SelectObject(dc,oldPen);DeleteObject(pen);
        }
        if(enabled&&GetFocus()==tab&&index==TabCtrl_GetCurFocus(tab)&&!(SendMessageW(tab,WM_QUERYUISTATE,0,0)&UISF_HIDEFOCUS)){
            RECT focus=card;InflateRect(&focus,-px(3),-px(3));drawFocusRing(dc,focus,7);
        }
    }
    SelectObject(dc,oldFont);
}

int& sectionTabHot(HWND tab){return tab==gEditorTabs?gEditorTabHot:gResponseTabHot;}

void paintSectionTabs(HWND tab,HDC dc) {
    RECT client{};GetClientRect(tab,&client);FillRect(dc,&client,gWhiteBrush);
    auto oldFont=(HFONT)SelectObject(dc,gUiFont);SetBkMode(dc,TRANSPARENT);
    int selected=TabCtrl_GetCurSel(tab);bool enabled=IsWindowEnabled(tab)!=FALSE;
    for(int index=0;index<TabCtrl_GetItemCount(tab);++index){
        RECT item{};TabCtrl_GetItemRect(tab,index,&item);item.top=client.top;item.bottom=client.bottom;
        if(enabled&&index==sectionTabHot(tab)){RECT hover=item;InflateRect(&hover,-px(3),-px(4));fillRoundRect(dc,hover,COLOR_HOVER,HOVER_DIAMETER);}
        wchar_t label[64]{};TCITEMW info{};info.mask=TCIF_TEXT;info.pszText=label;info.cchTextMax=64;TabCtrl_GetItem(tab,index,&info);
        RECT text=item;text.bottom-=px(2);SetTextColor(dc,!enabled?COLOR_DISABLED_TEXT:(index==selected?COLOR_ACCENT:COLOR_SECONDARY));
        DrawTextW(dc,label,-1,&text,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
        if(index==selected){
            SIZE size{};GetTextExtentPoint32W(dc,label,lstrlenW(label),&size);
            int center=(item.left+item.right)/2;RECT underline{center-size.cx/2,client.bottom-px(2),center+(size.cx+1)/2,client.bottom};
            FillRect(dc,&underline,enabled?gAccentBrush:gBorderBrush);
        }
        if(enabled&&GetFocus()==tab&&index==TabCtrl_GetCurFocus(tab)&&!(SendMessageW(tab,WM_QUERYUISTATE,0,0)&UISF_HIDEFOCUS)){
            RECT focus=item;InflateRect(&focus,-px(4),-px(5));drawFocusRing(dc,focus);
        }
    }
    SelectObject(dc,oldFont);
}

LRESULT CALLBACK sectionTabsProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR) {
    // Tab controls do not support NM_CUSTOMDRAW. Paint the strip ourselves,
    // while keeping the native control's selection, keyboard and accessibility.
    if(message==WM_ERASEBKGND)return 1;
    if(message==WM_PRINTCLIENT){paintSectionTabs(h,(HDC)w);return 0;}
    if(message==WM_PAINT){
        PAINTSTRUCT paint{};HDC dc=BeginPaint(h,&paint);RECT client{};GetClientRect(h,&client);
        if(!IsRectEmpty(&client)){
            ui::drawing::PaintBuffer buffer(dc,client);
            paintSectionTabs(h,buffer.context());
        }
        EndPaint(h,&paint);return 0;
    }
    if(message==WM_MOUSEMOVE){
        TCHITTESTINFO hit{};hit.pt={(short)LOWORD(l),(short)HIWORD(l)};int hot=TabCtrl_HitTest(h,&hit);
        if(hot!=sectionTabHot(h)){sectionTabHot(h)=hot;InvalidateRect(h,nullptr,FALSE);}
        TRACKMOUSEEVENT tracking{sizeof(tracking),TME_LEAVE,h,0};TrackMouseEvent(&tracking);
    }
    if(message==WM_MOUSELEAVE||message==WM_ENABLE){sectionTabHot(h)=-1;InvalidateRect(h,nullptr,FALSE);}
    if(message==WM_NCDESTROY){sectionTabHot(h)=-1;RemoveWindowSubclass(h,sectionTabsProc,id);}
    LRESULT result=DefSubclassProc(h,message,w,l);
    if(message==WM_SETFOCUS||message==WM_KILLFOCUS||message==WM_UPDATEUISTATE||message==TCM_SETCURSEL||message==TCM_SETCURFOCUS||message==WM_KEYDOWN||message==WM_LBUTTONDOWN)
        InvalidateRect(h,nullptr,FALSE);
    return result;
}

// Each segment has one rounded outer end and one flush join.
// Sample only the corner pixels; GDI can fill the straight spans directly.
void drawRoundedSegment(HDC dc,RECT bounds,bool leftEnd,COLORREF fill,COLORREF border) {
    const int stroke=std::max(1,px(1));
    const int radius=std::min({px(REQUEST_CONTROL_CORNER_DIAMETER)/2,
                               int(bounds.bottom-bounds.top)/2,int(bounds.right-bounds.left)});
    HBRUSH solid=(HBRUSH)GetStockObject(DC_BRUSH);
    SetDCBrushColor(dc,border);FillRect(dc,&bounds,solid);
    RECT inside=bounds;inside.top+=stroke;inside.bottom-=stroke;
    if(leftEnd)inside.left+=stroke;else inside.right-=stroke;
    SetDCBrushColor(dc,fill);FillRect(dc,&inside,solid);
    const int samples=4,total=samples*samples;
    for(int y=0;y<radius;++y)for(int x=0;x<radius;++x){
        int outer=0,inner=0;
        for(int sy=0;sy<samples;++sy)for(int sx=0;sx<samples;++sx){
            double dx=radius-x-(sx+0.5)/samples,dy=radius-y-(sy+0.5)/samples;
            double distance=dx*dx+dy*dy;
            outer+=distance<=radius*radius;
            inner+=distance<=(radius-stroke)*(radius-stroke);
        }
        auto channel=[&](int edge,int face){return ((total-outer)*255+(outer-inner)*edge+inner*face+total/2)/total;};
        COLORREF color=RGB(channel(GetRValue(border),GetRValue(fill)),channel(GetGValue(border),GetGValue(fill)),channel(GetBValue(border),GetBValue(fill)));
        int column=leftEnd?bounds.left+x:bounds.right-1-x;
        SetPixelV(dc,column,bounds.top+y,color);SetPixelV(dc,column,bounds.bottom-1-y,color);
    }
}

// Mirror the two strokes so both tips have identical coverage at fractional DPI.
void drawDropdownChevron(HDC dc,int cx,int cy,COLORREF ink,COLORREF face) {
    const int half=px(4);
    const double weight=1.4*gDpi/96.0;
    for(int x=0;x<=half;++x){
        double center=cy+half*0.4-x*0.8;
        for(int y=cy-half;y<=cy+half;++y){
            double coverage=std::clamp(std::min(y+0.5,center+weight/2)-std::max(y-0.5,center-weight/2),0.0,1.0);
            if(coverage==0)continue;
            auto blend=[&](int a,int b){return int(a+(b-a)*coverage+0.5);};
            COLORREF color=RGB(blend(GetRValue(face),GetRValue(ink)),blend(GetGValue(face),GetGValue(ink)),blend(GetBValue(face),GetBValue(ink)));
            SetPixelV(dc,cx-x,y,color);SetPixelV(dc,cx+x,y,color);
        }
    }
}

void drawEnvironmentBadge(HDC dc,RECT badge,const wstring& label) {
    if(label.empty())return;
    fillRoundRect(dc,badge,COLOR_ENV_BADGE,SMALL_DIAMETER);
    auto font=SelectObject(dc,gEntryTypeFont);
    auto color=SetTextColor(dc,COLOR_ENV_LABEL);
    int length=IS_HIGH_SURROGATE(label[0])&&label.size()>1?2:1;
    DrawTextW(dc,label.c_str(),length,&badge,DT_SINGLELINE|DT_VCENTER|DT_CENTER|DT_NOPREFIX);
    SelectObject(dc,font);SetTextColor(dc,color);
}

void drawRequestControl(const DRAWITEMSTRUCT* draw) {
    HDC dc=draw->hDC;RECT rect=draw->rcItem;
    bool disabled=(draw->itemState&ODS_DISABLED)!=0,pressed=(draw->itemState&ODS_SELECTED)!=0;
    bool hot=!disabled&&gRequestToolbarHot==draw->hwndItem;
    bool url=draw->CtlID==IDC_URL_FRAME;
    bool save=draw->CtlID==IDC_SAVE,more=draw->CtlID==IDC_SAVE_MORE,send=draw->CtlID==IDC_SEND;
    bool environment=draw->CtlID==IDC_ENVIRONMENT,manage=draw->CtlID==IDC_ENVIRONMENT_MENU;
    bool inputFocused=GetFocus()==gUrl||GetFocus()==gMethod;
    wstring label=textOf(draw->hwndItem);
    bool saved=save&&label==L"已保存",failed=save&&gSaveFailed;
    const auto variant=send ? ButtonVariant::Primary :
        (draw->CtlID==IDC_CANCEL ? ButtonVariant::Cancel : ButtonVariant::Toolbar);
    auto [background,border,foreground]=url ?
        ButtonColors{COLOR_WHITE,fieldBorder(inputFocused,false),COLOR_PRIMARY} :
        buttonColors(variant,{hot,pressed,disabled,false});
    if(!disabled && saved)foreground=COLOR_SAVED;
    if(!disabled && failed)foreground=COLOR_SAVE_FAILED;
    int savedDc=SaveDC(dc);IntersectClipRect(dc,rect.left,rect.top,rect.right,rect.bottom);
    if(url&&gUrl){
        RECT editor{};GetWindowRect(gUrl,&editor);
        MapWindowPoints(nullptr,draw->hwndItem,(POINT*)&editor,2);
        ExcludeClipRect(dc,editor.left,editor.top,editor.right,editor.bottom);
    }
    if(url){drawRoundedSegment(dc,rect,false,background,border);RestoreDC(dc,savedDc);return;}
    FillRect(dc,&rect,gWhiteBrush);
    if(save&&!(GetWindowLongPtrW(gSaveMore,GWL_STYLE)&WS_VISIBLE)){
        RECT left=rect,right=rect;
        left.right=right.left=(rect.left+rect.right)/2;
        drawRoundedSegment(dc,left,true,background,border);
        drawRoundedSegment(dc,right,false,background,border);
    }else if(environment||save||manage||more){
        drawRoundedSegment(dc,rect,environment||save,background,border);
    }else{
        ui::drawing::roundedRect(dc,rect,background,border,px(REQUEST_CONTROL_CORNER_DIAMETER),px(1));
    }
    RestoreDC(dc,savedDc);
    int cy=(rect.top+rect.bottom)/2+(pressed?px(1):0);
    auto oldFont=(HFONT)SelectObject(dc,send?gTreeFolderFont:gUiFont);SetBkMode(dc,TRANSPARENT);
    RECT textRect=rect;UINT format=DT_SINGLELINE|DT_VCENTER|DT_NOPREFIX;
    int saveIconCenter=0;
    if(environment){
        textRect.left+=px(9);textRect.right-=px(20);format|=DT_END_ELLIPSIS|DT_LEFT;
        if(!gData.activeEnvironment.empty()&&!label.empty()){
            RECT badge{textRect.left,cy-px(9),textRect.left+px(20),cy+px(9)};
            drawEnvironmentBadge(dc,badge,label);
            textRect.left=badge.right+px(5);
        }
    }else if(save){
        SIZE textSize{};GetTextExtentPoint32W(dc,label.c_str(),(int)label.size(),&textSize);
        int contentWidth=px(14)+px(6)+textSize.cx;
        int contentLeft=rect.left+((rect.right-rect.left)-contentWidth)/2;
        saveIconCenter=contentLeft+px(7);textRect.left=contentLeft+px(20);textRect.right=textRect.left+textSize.cx;
        if(pressed)OffsetRect(&textRect,0,px(1));format|=DT_CENTER;
    }else if(more||manage){
        HPEN separator=CreatePen(PS_SOLID,px(1),COLOR_BORDER);auto oldPen=(HPEN)SelectObject(dc,separator);
        MoveToEx(dc,rect.left,rect.top+px(7),nullptr);LineTo(dc,rect.left,rect.bottom-px(7));SelectObject(dc,oldPen);DeleteObject(separator);
    }else{
        textRect.left+=px(42);textRect.right-=px(8);format|=DT_LEFT;
        // Keep cancellation text readable when the request is waiting to stop.
        if(!save&&!send){textRect=rect;format=(format&~DT_LEFT)|DT_CENTER;}
    }
    SetTextColor(dc,foreground);
    if(!more&&!manage)DrawTextW(dc,label.c_str(),-1,&textRect,format);
    HPEN pen=CreatePen(PS_SOLID,px(1),foreground);auto oldPen=(HPEN)SelectObject(dc,pen);auto oldBrush=(HBRUSH)SelectObject(dc,GetStockObject(NULL_BRUSH));
    if(manage){
        int cx=(rect.left+rect.right)/2;
        for(int offset:{-3,0,3}){MoveToEx(dc,cx-px(5),cy+px(offset),nullptr);LineTo(dc,cx+px(5),cy+px(offset));}
    }else if(environment||more){
        int cx=environment?rect.right-px(10):(rect.left+rect.right)/2;
        drawDropdownChevron(dc,cx,cy,foreground,background);
    }else if(save){
        int cx=saveIconCenter;
        if(saved){MoveToEx(dc,cx-px(5),cy,nullptr);LineTo(dc,cx-px(1),cy+px(4));LineTo(dc,cx+px(6),cy-px(4));}
        else if(failed){Ellipse(dc,cx-px(6),cy-px(6),cx+px(7),cy+px(7));MoveToEx(dc,cx,cy-px(3),nullptr);LineTo(dc,cx,cy+px(1));SetPixelV(dc,cx,cy+px(3),foreground);}
        else {
            POINT disk[]={{cx-px(6),cy-px(6)},{cx+px(3),cy-px(6)},{cx+px(6),cy-px(3)},{cx+px(6),cy+px(6)},{cx-px(6),cy+px(6)},{cx-px(6),cy-px(6)}};Polyline(dc,disk,6);
            Rectangle(dc,cx-px(3),cy+px(1),cx+px(4),cy+px(6));MoveToEx(dc,cx-px(3),cy-px(6),nullptr);LineTo(dc,cx-px(3),cy-px(2));LineTo(dc,cx+px(3),cy-px(2));LineTo(dc,cx+px(3),cy-px(6));
        }
    }else if(send){
        int cx=rect.left+px(26);POINT plane[]={{cx-px(7),cy-px(6)},{cx+px(7),cy},{cx-px(7),cy+px(6)},{cx-px(4),cy},{cx-px(7),cy-px(6)}};Polyline(dc,plane,5);MoveToEx(dc,cx-px(4),cy,nullptr);LineTo(dc,cx+px(7),cy);
    }
    SelectObject(dc,oldBrush);SelectObject(dc,oldPen);DeleteObject(pen);SelectObject(dc,oldFont);
    if(save&&!saved&&gSaveStatus==L"未保存"){RECT dot{saveIconCenter+px(4),cy-px(11),saveIconCenter+px(9),cy-px(6)};fillRoundRect(dc,dot,COLOR_ACCENT,SMALL_DIAMETER);}
    if((draw->itemState&ODS_FOCUS)&&!(draw->itemState&ODS_NOFOCUSRECT)){RECT focus=rect;InflateRect(&focus,-px(FOCUS_INSET),-px(FOCUS_INSET));drawFocusRing(dc,focus);}
}

void drawMethodLabel(HDC dc,RECT bounds,const wstring& method,bool disabled) {
    int saved=SaveDC(dc);
    SelectObject(dc,gTreeFolderFont);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,methodStyle(method,disabled).text);
    DrawTextW(dc,method.c_str(),-1,&bounds,DT_LEFT|DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
    RestoreDC(dc,saved);
}

void drawButton(const DRAWITEMSTRUCT* draw) {
    if(draw->CtlID==IDC_SUMMARY){
        FillRect(draw->hDC,&draw->rcItem,gWhiteBrush);
        auto tab=selectedTab();COLORREF color=COLOR_SECONDARY;
        if(tab&&!tab->sending&&tab->summary.find(L"已取消")!=0){
            if(tab->summary.find(L"网络错误")==0||tab->statusCode>=400)color=COLOR_ERROR_TEXT;
            else if(tab->statusCode>=200&&tab->statusCode<300)color=COLOR_HTTP_SUCCESS;
        }
        int saved=SaveDC(draw->hDC);SelectObject(draw->hDC,gUiFont);SetBkMode(draw->hDC,TRANSPARENT);SetTextColor(draw->hDC,color);
        RECT rect=draw->rcItem;wstring label=tab&&tab->sending?tab->summary:responseToolbarText(textOf(draw->hwndItem));
        if(tab&&tab->sending){
            SIZE size{};GetTextExtentPoint32W(draw->hDC,label.c_str(),(int)label.size(),&size);
            int x=rect.right-size.cx-px(13),y=(rect.top+rect.bottom)/2;
            drawRequestSpinner(draw->hDC,x,y,tab->started);
        }
        DrawTextW(draw->hDC,label.c_str(),-1,&rect,DT_RIGHT|DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
        RestoreDC(draw->hDC,saved);return;
    }
    if(draw->CtlID==IDC_BODY_TYPE||draw->CtlID==IDC_METHOD||(gCellEditor&&draw->hwndItem==gCellEditor)){
        bool closed=(draw->itemState&ODS_COMBOBOXEDIT)!=0;
        bool selected=!closed&&(draw->itemState&ODS_SELECTED)!=0;
        FillRect(draw->hDC,&draw->rcItem,selected?gSelectedBrush:gWhiteBrush);
        if(draw->itemID!=(UINT)-1){
            LRESULT length=SendMessageW(draw->hwndItem,CB_GETLBTEXTLEN,draw->itemID,0);
            wstring label(length>=0?(size_t)length+1:1,L'\0');
            if(length>=0){SendMessageW(draw->hwndItem,CB_GETLBTEXT,draw->itemID,(LPARAM)label.data());label.resize((size_t)length);}
            int saved=SaveDC(draw->hDC);SelectObject(draw->hDC,gUiFont);SetBkMode(draw->hDC,TRANSPARENT);
            SetTextColor(draw->hDC,(draw->itemState&ODS_DISABLED)?COLOR_SECONDARY:COLOR_PRIMARY);
            RECT textRect=draw->rcItem;textRect.left+=px(10);textRect.right-=px(8);
            if(draw->CtlID==IDC_METHOD)drawMethodLabel(draw->hDC,textRect,label,(draw->itemState&ODS_DISABLED)!=0);
            else DrawTextW(draw->hDC,label.c_str(),-1,&textRect,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
            RestoreDC(draw->hDC,saved);
        }
        if((draw->itemState&ODS_FOCUS)&&!(draw->itemState&ODS_NOFOCUSRECT)){
            RECT focus=draw->rcItem;InflateRect(&focus,-px(2),-px(2));drawFocusRing(draw->hDC,focus,5);
        }
        return;
    }
    if(draw->CtlID==IDC_SEARCH_FRAME||draw->CtlID==IDC_ADD_FOLDER){
        bool search=draw->CtlID==IDC_SEARCH_FRAME;
        bool focused=GetFocus()==(search?gSearch:gAddFolder);
        bool hot=!search&&gAddFolderHot;
        bool pressed=!search&&(draw->itemState&ODS_SELECTED)!=0;
        const auto colors=buttonColors(ButtonVariant::Secondary,{hot,pressed,false,focused});
        const RECT& rect=draw->rcItem;
        FillRect(draw->hDC,&rect,gSidebarBrush);
        ui::drawing::roundedRect(draw->hDC,rect,colors.fill,fieldBorder(focused,hot),
                                 px(SEARCH_DIAMETER),px(1));
        if(!search){
            int cx=(rect.left+rect.right)/2,cy=(rect.top+rect.bottom)/2+(pressed?px(1):0);
            HPEN glyph=CreatePen(PS_SOLID,px(1),COLOR_PRIMARY);auto oldPen=(HPEN)SelectObject(draw->hDC,glyph);
            MoveToEx(draw->hDC,cx-px(5),cy,nullptr);LineTo(draw->hDC,cx+px(6),cy);
            MoveToEx(draw->hDC,cx,cy-px(5),nullptr);LineTo(draw->hDC,cx,cy+px(6));
            SelectObject(draw->hDC,oldPen);DeleteObject(glyph);
        }
        return;
    }
    if(draw->CtlID==IDC_URL_HOST){
        drawBufferedItem(*draw,[](const DRAWITEMSTRUCT& item){
            HDC dc=item.hDC;RECT rect=item.rcItem;FillRect(dc,&rect,gWhiteBrush);
            fillRoundRect(dc,rect,gRequestToolbarHot==item.hwndItem?COLOR_HOST_HOT:COLOR_HOST_FACE,SMALL_DIAMETER);
            auto font=SelectObject(dc,gUiFont);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,COLOR_PRIMARY);
            RECT label=rect;InflateRect(&label,-px(8),0);
            auto host=textOf(item.hwndItem);
            DrawTextW(dc,host.c_str(),-1,&label,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
            SelectObject(dc,font);
            if(item.itemState&ODS_FOCUS)drawFocusRing(dc,rect);
        });return;
    }
    if(draw->CtlID==IDC_ENVIRONMENT||draw->CtlID==IDC_ENVIRONMENT_MENU||draw->CtlID==IDC_SAVE||draw->CtlID==IDC_SAVE_MORE){
        drawBufferedItem(*draw,[](const DRAWITEMSTRUCT& item){drawRequestControl(&item);});return;
    }
    if(draw->CtlID==IDC_TAB_OVERFLOW||draw->CtlID==IDC_URL_FRAME||draw->CtlID==IDC_SEND||draw->CtlID==IDC_CANCEL){drawRequestControl(draw);return;}
    if(draw->CtlID==IDC_RESPONSE_MODE_DIVIDER){
        FillRect(draw->hDC,&draw->rcItem,gWhiteBrush);
        RECT line=draw->rcItem;line.left=(line.left+line.right)/2;line.right=line.left+px(1);line.top+=px(6);line.bottom-=px(6);
        FillRect(draw->hDC,&line,gBorderBrush);return;
    }
    if(draw->CtlID==IDC_RESPONSE_MODE||draw->CtlID==IDC_RESPONSE_FIND){
        bool disabled=(draw->itemState&ODS_DISABLED)!=0,pressed=(draw->itemState&ODS_SELECTED)!=0;
        bool hot=!disabled&&gResponseToolbarHot==draw->hwndItem;
        FillRect(draw->hDC,&draw->rcItem,gWhiteBrush);
        if(!disabled&&(hot||pressed))fillRoundRect(draw->hDC,draw->rcItem,pressed?COLOR_ICON_PRESSED:COLOR_HOVER,HOVER_DIAMETER);
        COLORREF foreground=disabled?COLOR_DISABLED_TEXT:(hot||pressed?COLOR_PRIMARY:COLOR_SECONDARY);
        // Retain the window text as the accessible name; the toolbar shows icons only.
        HPEN pen=CreatePen(PS_SOLID,px(1),foreground);auto oldPen=(HPEN)SelectObject(draw->hDC,pen);auto oldBrush=(HBRUSH)SelectObject(draw->hDC,GetStockObject(NULL_BRUSH));
        int cx=(draw->rcItem.left+draw->rcItem.right)/2,cy=(draw->rcItem.top+draw->rcItem.bottom)/2;
        if(draw->CtlID==IDC_RESPONSE_MODE){
            int x=cx-px(5);
            for(int side:{-1,1}){
                POINT brace[]={{x+side*px(2),cy-px(6)},{x+side*px(4),cy-px(6)},{x+side*px(4),cy-px(2)},
                    {x+side*px(6),cy},{x+side*px(4),cy+px(2)},{x+side*px(4),cy+px(6)},{x+side*px(2),cy+px(6)}};
                Polyline(draw->hDC,brace,7);
            }
            int arrow=cx+px(11);MoveToEx(draw->hDC,arrow-px(3),cy-px(1),nullptr);LineTo(draw->hDC,arrow,cy+px(2));LineTo(draw->hDC,arrow+px(3),cy-px(1));
        }else{
            int x=cx-px(6);Ellipse(draw->hDC,x,cy-px(6),x+px(10),cy+px(4));MoveToEx(draw->hDC,x+px(8),cy+px(3),nullptr);LineTo(draw->hDC,x+px(13),cy+px(8));
        }
        SelectObject(draw->hDC,oldBrush);SelectObject(draw->hDC,oldPen);DeleteObject(pen);
        if((draw->itemState&ODS_FOCUS)&&!(draw->itemState&ODS_NOFOCUSRECT)){RECT focus=draw->rcItem;InflateRect(&focus,-px(3),-px(3));drawFocusRing(draw->hDC,focus);}return;
    }
    if(draw->CtlID==IDC_RESPONSE_FIND_PANEL){
        FillRect(draw->hDC,&draw->rcItem,gWhiteBrush);
        HPEN pen=CreatePen(PS_SOLID,px(1),COLOR_FIND_BORDER);auto oldPen=(HPEN)SelectObject(draw->hDC,pen);auto oldBrush=(HBRUSH)SelectObject(draw->hDC,GetStockObject(NULL_BRUSH));
        Rectangle(draw->hDC,draw->rcItem.left,draw->rcItem.top,draw->rcItem.right,draw->rcItem.bottom);SelectObject(draw->hDC,oldBrush);SelectObject(draw->hDC,oldPen);DeleteObject(pen);return;
    }
    if(draw->CtlID==IDC_RESPONSE_FIND_PREV||draw->CtlID==IDC_RESPONSE_FIND_NEXT||draw->CtlID==IDC_RESPONSE_FIND_CLOSE){
        bool pressed=(draw->itemState&ODS_SELECTED)!=0,hot=(draw->itemState&ODS_HOTLIGHT)!=0;
        FillRect(draw->hDC,&draw->rcItem,gWhiteBrush);
        if(hot||pressed){RECT hover=draw->rcItem;InflateRect(&hover,-px(2),-px(2));fillRoundRect(draw->hDC,hover,pressed?COLOR_ICON_PRESSED:COLOR_HOVER,HOVER_DIAMETER);}
        int cx=(draw->rcItem.left+draw->rcItem.right)/2,cy=(draw->rcItem.top+draw->rcItem.bottom)/2+(pressed?px(1):0);
        HPEN glyph=CreatePen(PS_SOLID,px(2),(draw->itemState&ODS_DISABLED)?COLOR_FIND_DISABLED:(hot?COLOR_PRIMARY:COLOR_SECONDARY));auto oldPen=(HPEN)SelectObject(draw->hDC,glyph);
        if(draw->CtlID==IDC_RESPONSE_FIND_CLOSE){
            int radius=px(4);MoveToEx(draw->hDC,cx-radius,cy-radius,nullptr);LineTo(draw->hDC,cx+radius,cy+radius);
            MoveToEx(draw->hDC,cx+radius,cy-radius,nullptr);LineTo(draw->hDC,cx-radius,cy+radius);
        }else{
            int tip=draw->CtlID==IDC_RESPONSE_FIND_PREV?-px(3):px(3);
            MoveToEx(draw->hDC,cx-px(4),cy-tip,nullptr);LineTo(draw->hDC,cx,cy+tip);LineTo(draw->hDC,cx+px(4),cy-tip);
        }
        SelectObject(draw->hDC,oldPen);DeleteObject(glyph);
        if((draw->itemState&ODS_FOCUS)&&!(draw->itemState&ODS_NOFOCUSRECT)){RECT focus=draw->rcItem;InflateRect(&focus,-px(2),-px(2));drawFocusRing(draw->hDC,focus);}return;
    }
    if(draw->CtlID==IDC_EMPTY_NEW_REQUEST){
        bool pressed=(draw->itemState&ODS_SELECTED)!=0;
        FillRect(draw->hDC,&draw->rcItem,gWhiteBrush);
        const auto colors=buttonColors(ButtonVariant::Primary,{false,pressed,false,false});
        fillRoundRect(draw->hDC,draw->rcItem,colors.fill,EMPTY_ACTION_DIAMETER);
        wchar_t label[64]{};GetWindowTextW(draw->hwndItem,label,64);
        auto oldFont=(HFONT)SelectObject(draw->hDC,gUiFont);
        SetBkMode(draw->hDC,TRANSPARENT);SetTextColor(draw->hDC,colors.text);
        RECT textRect=draw->rcItem;DrawTextW(draw->hDC,label,-1,&textRect,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
        SelectObject(draw->hDC,oldFont);
        if((draw->itemState&ODS_FOCUS)&&!(draw->itemState&ODS_NOFOCUSRECT)){
            RECT focus=draw->rcItem;InflateRect(&focus,-px(FOCUS_INSET),-px(FOCUS_INSET));
            drawFocusRing(draw->hDC,focus,FOCUS_DIAMETER,COLOR_WHITE);
        }
        return;
    }
    bool pressed=(draw->itemState&ODS_SELECTED)!=0,disabled=(draw->itemState&ODS_DISABLED)!=0;
    bool hot=!disabled&&(gRequestToolbarHot==draw->hwndItem||(draw->itemState&ODS_HOTLIGHT)!=0);
    bool focused=(draw->itemState&ODS_FOCUS)!=0;
    const auto colors=buttonColors(ButtonVariant::Secondary,{hot,pressed,disabled,focused});
    FillRect(draw->hDC,&draw->rcItem,gWhiteBrush);
    ui::drawing::roundedRect(draw->hDC,draw->rcItem,colors.fill,colors.border,px(BUTTON_DIAMETER),px(1));
    wchar_t text[128]{};GetWindowTextW(draw->hwndItem,text,128);HFONT oldFont=(HFONT)SelectObject(draw->hDC,gUiFont);
    SetBkMode(draw->hDC,TRANSPARENT);SetTextColor(draw->hDC,colors.text);
    RECT textRect=draw->rcItem;DrawTextW(draw->hDC,text,-1,&textRect,DT_CENTER|DT_VCENTER|DT_SINGLELINE);SelectObject(draw->hDC,oldFont);
    if(focused&&!(draw->itemState&ODS_NOFOCUSRECT))drawFocusRing(draw->hDC,draw->rcItem,7);
}

// The multiline editors and response header list keep native text selection and
// scrolling, but use the same quiet one-pixel border as the other inputs.
LRESULT CALLBACK flatSurfaceProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR) {
    if(message==WM_NCCALCSIZE){
        LRESULT result=DefSubclassProc(h,message,w,l);
        // Reserve our own one-pixel frame. A native WS_BORDER Rich Edit can
        // repaint a sunken edge after WM_NCPAINT, obscuring a custom overlay.
        auto rect=w?&((NCCALCSIZE_PARAMS*)l)->rgrc[0]:(RECT*)l;
        InflateRect(rect,-1,-1);return result;
    }
    if(message==WM_PRINT){
        LRESULT result=DefSubclassProc(h,message,w,l);
        if(w&&(l&PRF_NONCLIENT)){
            RECT bounds{};GetWindowRect(h,&bounds);OffsetRect(&bounds,-bounds.left,-bounds.top);
            FrameRect((HDC)w,&bounds,GetFocus()==h?gAccentBrush:gBorderBrush);
        }
        return result;
    }
    if(message==WM_NCPAINT){
        LRESULT result=DefSubclassProc(h,message,w,l);
        HDC dc=GetWindowDC(h);
        if(dc){RECT bounds{};GetWindowRect(h,&bounds);OffsetRect(&bounds,-bounds.left,-bounds.top);
            FrameRect(dc,&bounds,GetFocus()==h?gAccentBrush:gBorderBrush);ReleaseDC(h,dc);}
        return result;
    }
    LRESULT result=DefSubclassProc(h,message,w,l);
    if(message==WM_SETFOCUS||message==WM_KILLFOCUS)RedrawWindow(h,nullptr,nullptr,RDW_INVALIDATE|RDW_FRAME|RDW_NOERASE);
    if(message==WM_NCDESTROY)RemoveWindowSubclass(h,flatSurfaceProc,id);
    return result;
}
void attachFlatSurface(HWND control) {
    SetWindowLongPtrW(control,GWL_STYLE,GetWindowLongPtrW(control,GWL_STYLE)&~(LONG_PTR)WS_BORDER);
    SetWindowLongPtrW(control,GWL_EXSTYLE,GetWindowLongPtrW(control,GWL_EXSTYLE)&~(LONG_PTR)(WS_EX_CLIENTEDGE|WS_EX_STATICEDGE));
    SetWindowSubclass(control,flatSurfaceProc,16,0);
    SetWindowPos(control,nullptr,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE|SWP_FRAMECHANGED);
}

wstring selectedComboText(HWND combo) {
    int selected=(int)SendMessageW(combo,CB_GETCURSEL,0,0);
    if(selected<0)return {};
    LRESULT length=SendMessageW(combo,CB_GETLBTEXTLEN,selected,0);
    if(length<0)return {};
    wstring value((size_t)length+1,L'\0');
    LRESULT copied=SendMessageW(combo,CB_GETLBTEXT,selected,(LPARAM)value.data());
    if(copied<0)return {};
    value.resize((size_t)copied);return value;
}
void selectComboText(HWND combo,const wstring& value) {
    LRESULT index=SendMessageW(combo,CB_FINDSTRINGEXACT,(WPARAM)-1,(LPARAM)value.c_str());
    if(index==CB_ERR)index=SendMessageW(combo,CB_ADDSTRING,0,(LPARAM)value.c_str());
    SendMessageW(combo,CB_SETCURSEL,index,0);
}
void sizeMethodDropdown() {
    const int rowHeight=px(REQUEST_BAR_HEIGHT);
    SendMessageW(gMethod,CB_SETITEMHEIGHT,(WPARAM)-1,rowHeight);
    RECT bounds{};GetClientRect(gMethod,&bounds);
    // The native combo adds its own chrome to the selected item's height.
    SendMessageW(gMethod,CB_SETITEMHEIGHT,(WPARAM)-1,2*rowHeight-bounds.bottom);
    SendMessageW(gMethod,CB_SETITEMHEIGHT,0,px(COMBO_ROW_HEIGHT));
}
void paintDropdown(HWND h,HDC dc) {
    RECT rect{};GetClientRect(h,&rect);FillRect(dc,&rect,gWhiteBrush);
    bool disabled=IsWindowEnabled(h)==FALSE,focused=GetFocus()==h;
    COLORREF border=h==gMethod ? fieldBorder(focused||GetFocus()==gUrl,false) :
                                fieldBorder(focused,gDropdownHot==h);
    wstring label=selectedComboText(h);
    COLORREF background=disabled?COLOR_DISABLED_FACE:COLOR_WHITE;
    if(h==gMethod&&!disabled)background=methodStyle(label,false).background;
    if(h==gMethod){
        drawRoundedSegment(dc,rect,true,background,border);
        RECT divider{rect.right-1,rect.top+px(1),rect.right,rect.bottom-px(1)};
        SetDCBrushColor(dc,COLOR_INPUT_BORDER);FillRect(dc,&divider,(HBRUSH)GetStockObject(DC_BRUSH));
    }else{
        ui::drawing::roundedRect(dc,rect,background,border,px(FIELD_DIAMETER),std::max(1,px(1)));
    }
    auto oldFont=(HFONT)SelectObject(dc,gUiFont);SetBkMode(dc,TRANSPARENT);
    SetTextColor(dc,disabled?COLOR_DISABLED_TEXT:COLOR_PRIMARY);
    RECT textRect=rect;textRect.left+=px(12);textRect.right-=px(28);
    if(h==gMethod)drawMethodLabel(dc,textRect,label,disabled);
    else DrawTextW(dc,label.c_str(),-1,&textRect,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
    SelectObject(dc,oldFont);
    HPEN pen=CreatePen(PS_SOLID,std::max(1,px(1)),disabled?COLOR_DISABLED_TEXT:COLOR_SECONDARY);
    auto oldPen=SelectObject(dc,pen);int cx=rect.right-px(15),cy=(rect.top+rect.bottom)/2;
    MoveToEx(dc,cx-px(4),cy-px(1),nullptr);LineTo(dc,cx,cy+px(3));
    // LineTo excludes its endpoint; include the right tip so both arms are complete.
    LineTo(dc,cx+px(4)+1,cy-px(1)-1);
    SelectObject(dc,oldPen);DeleteObject(pen);
}
LRESULT CALLBACK dropdownProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR) {
    if(message==WM_ERASEBKGND)return 1;
    if(message==WM_PAINT){PAINTSTRUCT paint{};HDC dc=BeginPaint(h,&paint);paintDropdown(h,dc);EndPaint(h,&paint);return 0;}
    if(message==WM_PRINT||message==WM_PRINTCLIENT){if(w)paintDropdown(h,(HDC)w);return 0;}
    if(message==WM_MOUSEMOVE&&gDropdownHot!=h){HWND previous=gDropdownHot;gDropdownHot=h;if(previous)InvalidateRect(previous,nullptr,FALSE);TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,h,0};TrackMouseEvent(&track);InvalidateRect(h,nullptr,FALSE);}
    if(message==WM_MOUSELEAVE&&gDropdownHot==h){gDropdownHot=nullptr;InvalidateRect(h,nullptr,FALSE);}
    if(message==WM_NCDESTROY){if(gDropdownHot==h)gDropdownHot=nullptr;RemoveWindowSubclass(h,dropdownProc,id);return DefSubclassProc(h,message,w,l);}
    LRESULT result=DefSubclassProc(h,message,w,l);
    if(h==gMethod&&gUrlFrame&&(message==WM_SETFOCUS||message==WM_KILLFOCUS))InvalidateRect(gUrlFrame,nullptr,FALSE);
    if(message==WM_SETFOCUS||message==WM_KILLFOCUS||message==WM_ENABLE||message==CB_SETCURSEL||message==WM_KEYDOWN||message==WM_LBUTTONUP)
        InvalidateRect(h,nullptr,FALSE);
    return result;
}

ApiFolder* findFolderForRequestIn(ApiFolder& folder,ApiRequest* request) {
    for(auto& item:folder.requests)if(item.get()==request)return &folder;
    for(auto& child:folder.children)if(auto found=findFolderForRequestIn(*child,request))return found;
    return nullptr;
}
ApiFolder* findFolderForRequest(ApiRequest* request){for(auto& f:gData.folders)if(auto found=findFolderForRequestIn(*f,request))return found;return nullptr;}
ApiFolder* findFolderByIdIn(ApiFolder& folder,const string& id) {
    if(folder.id==id)return &folder;for(auto& child:folder.children)if(auto found=findFolderByIdIn(*child,id))return found;return nullptr;
}
ApiFolder* findFolderById(const string& id){for(auto& folder:gData.folders)if(auto found=findFolderByIdIn(*folder,id))return found;return nullptr;}
ApiRequest* firstRequestIn(ApiFolder& folder){if(!folder.requests.empty())return folder.requests.front().get();for(auto& child:folder.children)if(auto request=firstRequestIn(*child))return request;return nullptr;}
bool treeItemIsRevealed(HTREEITEM item) {
    for(HTREEITEM parent=TreeView_GetParent(gTree,item);parent;parent=TreeView_GetParent(gTree,parent)){
        TVITEMW info{};info.hItem=parent;info.mask=TVIF_STATE;info.stateMask=TVIS_EXPANDED;TreeView_GetItem(gTree,&info);
        if((info.state&TVIS_EXPANDED)==0)return false;
    }
    return true;
}
void rememberTreeExpansion(HTREEITEM item) {
    if(!item||gRebuildingTree||gSelectingTree||!gRenderedSearch.empty()||!trimWide(textOf(gSearch)).empty())return;
    TVITEMW info{};info.hItem=item;info.mask=TVIF_PARAM|TVIF_STATE;info.stateMask=TVIS_EXPANDED;
    if(!TreeView_GetItem(gTree,&info))return;
    auto ref=(NodeRef*)info.lParam;if(!ref)return;
    const bool expanded=(info.state&TVIS_EXPANDED)!=0;
    if(ref->kind==NodeRef::Kind::Folder)((ApiFolder*)ref->value)->expanded=expanded;
    else if(ref->kind==NodeRef::Kind::Request){
        auto request=(ApiRequest*)ref->value;
        if(expanded)gExpandedRequests.insert(request->id);else gExpandedRequests.erase(request->id);
    }
}
LRESULT CALLBACK treeExpansionProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR) {
    if(message==WM_NCDESTROY){RemoveWindowSubclass(h,treeExpansionProc,id);return DefSubclassProc(h,message,w,l);}
    LRESULT result=DefSubclassProc(h,message,w,l);
    // Once TVIS_EXPANDEDONCE is set, TVM_EXPAND can skip expansion notifications.
    // Record the actual result for sidebar toggles as well as native keyboard notifications.
    if(message==TVM_EXPAND)rememberTreeExpansion((HTREEITEM)l);
    return result;
}
void syncVisibleFolderExpansionState() {
    if (!gTree || !gRenderedSearch.empty() || !trimWide(textOf(gSearch)).empty()) return;
    gSidebar.syncFolderExpansion(gTree);
}

// Keep detached cases alive until the native tree has released their rows.
using RemovedCases = std::vector<std::unique_ptr<ApiRequestCase>>;
void detachCase(ApiRequest& request, ApiRequestCase* item, RemovedCases& removed) {
    auto& cases = request.cases;
    auto found = std::find_if(cases.begin(), cases.end(), [item](const auto& c){ return c.get() == item; });
    if (found == cases.end()) return;
    gSidebar.removeBranch(item);
    removed.push_back(std::move(*found));
    cases.erase(found);
    if (cases.empty()) gExpandedRequests.erase(request.id);
}

void endTreeDrag() {
    gDragRequest=nullptr;
    gDragTarget=nullptr;
    gDragHover=nullptr;
    TreeView_SelectDropTarget(gTree,nullptr);
    if(GetCapture()==gWindow)ReleaseCapture();
}

enum class TreeScroll { Reveal, KeepPosition };
void selectTreeTab(const std::shared_ptr<TabState>& tab, TreeScroll scroll = TreeScroll::Reveal);
void selectTreeValue(NodeRef::Kind kind, void* value, TreeScroll scroll = TreeScroll::Reveal);
struct SidebarFocus { NodeRef::Kind kind = NodeRef::Kind::Folder; void* value = nullptr; };
void refreshSidebar(bool structural = false, SidebarFocus focus = {}) {
    KillTimer(gWindow, SIDEBAR_SEARCH_TIMER);
    structural = structural || gSidebar.needsReset();
    const wstring query = trimWide(textOf(gSearch));
    const bool changed = query != gRenderedSearch;
    if (!structural && !changed && !gSidebar.hasEdits()) {
        InvalidateRect(gTree, nullptr, FALSE);
        return;
    }
    // A filter or a deletion can invalidate the current drop target.
    if (gDragRequest) endTreeDrag();
    const auto kind = gTreeSelection ? gTreeSelection->kind : NodeRef::Kind::Folder;
    void* preserve = structural && gTreeSelection ? gTreeSelection->value : nullptr;
    const bool visible = (GetWindowLongPtrW(gTree, GWL_STYLE) & WS_VISIBLE) != 0;
    if (visible) SendMessageW(gTree, WM_SETREDRAW, FALSE, 0);
    gRebuildingTree = true;
    const bool removedSelection = gTreeSelection && gTreeSelection->removed;
    if (removedSelection) {
        TreeView_SelectItem(gTree, nullptr);
        gTreeSelection = nullptr;
    }
    if (structural) {
        gTreeSelection = nullptr;
        gSidebar.reset(gTree, gData);
    }
    const auto view = gSidebar.render(gTree, query, gExpandedRequests, changed && !structural);
    gRenderedSearch = query;
    const bool empty = !query.empty() && !TreeView_GetRoot(gTree);
    setVisible(gSearchEmpty, empty);
    setVisible(gClearSearch, empty);
    if (focus.value) {
        auto item = gSidebar.find(focus.kind, focus.value);
        // An empty folder had no expand button. Show its first child without
        // reopening branches the user had explicitly collapsed.
        auto parent = item ? TreeView_GetParent(gTree, item) : nullptr;
        if (parent && query.empty() && TreeView_GetChild(gTree, parent) == item &&
            !TreeView_GetNextSibling(gTree, item) && TreeView_Expand(gTree, parent, TVE_EXPAND))
            syncVisibleFolderExpansionState();
        // A hidden new target must not leave Delete or F2 aimed at the old row.
        TreeView_SelectItem(gTree, item && treeItemIsRevealed(item) ? item : nullptr);
    } else if (removedSelection) {
        selectTreeTab(selectedTab(), TreeScroll::KeepPosition);
        if (!gTreeSelection && gSelectedFolder)
            selectTreeValue(NodeRef::Kind::Folder, gSelectedFolder, TreeScroll::KeepPosition);
    } else if (!gTreeSelection) {
        const auto item = preserve ? gSidebar.find(kind, preserve) : view.previousSelection;
        if (item && treeItemIsRevealed(item)) TreeView_SelectItem(gTree, item);
    }
    gRebuildingTree = false;
    if (visible) SendMessageW(gTree, WM_SETREDRAW, TRUE, 0);
    setVisible(gTree, !empty);
    if (!empty) {
        // The tree recalculates its scroll position when redraw resumes.
        // Restoring a hidden item would reopen a previously collapsed folder.
        if (view.firstVisible && TreeView_GetFirstVisible(gTree) != view.firstVisible &&
            treeItemIsRevealed(view.firstVisible))
            TreeView_SelectSetFirstVisible(gTree, view.firstVisible);
        RedrawWindow(gTree, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME);
    }
}

void rebuildTree() { refreshSidebar(true); }

void refreshRenamedNode(const void* value) {
    if (gTreeSelection && gTreeSelection->value == value && !GetWindowTextLengthW(gSearch) &&
        gSidebar.updateUnfilteredName(gTree, *gTreeSelection)) return;
    gSidebar.markEdited(value);
    refreshSidebar();
}

void scheduleSidebarSearch() {
    if (gSearchComposing) return;
    if (!GetWindowTextLengthW(gSearch)) {
        KillTimer(gWindow, SIDEBAR_SEARCH_TIMER);
        if (PostMessageW(gWindow, WM_SEARCH_CLEARED, 0, 0)) return;
    }
    if (!SetTimer(gWindow, SIDEBAR_SEARCH_TIMER, 45, nullptr)) refreshSidebar();
}

HTREEITEM findTreeRequest(ApiRequest* request) {
    return gSidebar.find(NodeRef::Kind::Request, request);
}
HTREEITEM findTreeValue(NodeRef::Kind kind,void* value) {
    return gSidebar.find(kind, value);
}
// Automatic tab changes may move the highlight, but only explicit navigation
// should scroll the catalog. TVM_SELECTITEM itself can move the viewport.
void selectTreeValue(NodeRef::Kind kind, void* value, TreeScroll scroll) {
    const auto item = findTreeValue(kind, value);
    if (!item || !treeItemIsRevealed(item)) return;
    const bool keep = scroll == TreeScroll::KeepPosition;
    if (keep && item == TreeView_GetSelection(gTree)) return;
    const auto first = keep && !gRebuildingTree ? TreeView_GetFirstVisible(gTree) : nullptr;
    gSelectingTree = true;
    TreeView_SelectItem(gTree, item);
    if (!keep) TreeView_EnsureVisible(gTree, item);
    else if (first && TreeView_GetFirstVisible(gTree) != first) TreeView_SelectSetFirstVisible(gTree, first);
    gSelectingTree = false;
}
void selectTreeRequest(ApiRequest* request, TreeScroll scroll = TreeScroll::Reveal) {
    if (request) selectTreeValue(NodeRef::Kind::Request, request, scroll);
}
void selectTreeTab(const std::shared_ptr<TabState>& tab, TreeScroll scroll) {
    if (!tab) return;
    if (tab->requestCase) selectTreeValue(NodeRef::Kind::Case, tab->requestCase, scroll);
    else selectTreeRequest(tab->request, scroll);
}

constexpr int SMALL_DIALOG_LABEL=910;
constexpr int SMALL_DIALOG_COMBO=911;
struct SmallDialogState { FolderPickerContext* folder=nullptr;HFONT body=nullptr,heading=nullptr; };
int dialogPx(HWND h,int value){return MulDiv(value,(int)uiDpi::forWindow(h),96);}
SmallDialogState* smallDialogState(HWND h){return (SmallDialogState*)GetWindowLongPtrW(h,GWLP_USERDATA);}

void updateSmallDialogFonts(HWND h) {
    auto* state=smallDialogState(h);if(!state)return;
    const UINT dpi=uiDpi::forWindow(h);
    HFONT body=ui::drawing::createFont(BODY_FONT,dpi);
    HFONT heading=ui::drawing::createFont(DIALOG_HEADING_FONT,dpi);
    for(HWND child=GetWindow(h,GW_CHILD);child;child=GetWindow(child,GW_HWNDNEXT))
        SendMessageW(child,WM_SETFONT,(WPARAM)(GetDlgCtrlID(child)==SMALL_DIALOG_LABEL?heading:body),TRUE);
    if(state->body)DeleteObject(state->body);if(state->heading)DeleteObject(state->heading);
    state->body=body;state->heading=heading;
}
void layoutSmallDialog(HWND h,bool picker) {
    RECT client{};GetClientRect(h,&client);int width=client.right,height=client.bottom;
    int margin=dialogPx(h,28),footerTop=height-dialogPx(h,64);
    MoveWindow(GetDlgItem(h,SMALL_DIALOG_LABEL),margin,dialogPx(h,25),width-2*margin,dialogPx(h,28),TRUE);
    if(picker){
        HWND combo=GetDlgItem(h,SMALL_DIALOG_COMBO);
        SendMessageW(combo,CB_SETITEMHEIGHT,(WPARAM)-1,dialogPx(h,31));
        SendMessageW(combo,CB_SETITEMHEIGHT,0,dialogPx(h,28));
        MoveWindow(combo,margin,dialogPx(h,66),width-2*margin,dialogPx(h,300),TRUE);
    }else MoveWindow(GetDlgItem(h,IDC_PROMPT_EDIT),margin+dialogPx(h,13),dialogPx(h,75),width-2*margin-dialogPx(h,26),dialogPx(h,25),TRUE);
    int buttonWidth=dialogPx(h,88),buttonTop=footerTop+dialogPx(h,14),buttonHeight=dialogPx(h,36);
    MoveWindow(GetDlgItem(h,IDCANCEL),width-margin-buttonWidth,buttonTop,buttonWidth,buttonHeight,TRUE);
    MoveWindow(GetDlgItem(h,IDOK),width-margin-2*buttonWidth-dialogPx(h,10),buttonTop,buttonWidth,buttonHeight,TRUE);
    InvalidateRect(h,nullptr,FALSE);
}
void paintSmallDialog(HWND h,HDC dc,bool picker) {
    RECT client{};GetClientRect(h,&client);FillRect(dc,&client,gWhiteBrush);
    RECT footer{0,client.bottom-dialogPx(h,64),client.right,client.bottom};FillRect(dc,&footer,gSidebarBrush);
    RECT divider{0,footer.top,client.right,footer.top+std::max(1,dialogPx(h,1))};FillRect(dc,&divider,gBorderBrush);
    if(!picker){
        RECT field{dialogPx(h,28),dialogPx(h,66),client.right-dialogPx(h,28),dialogPx(h,108)};
        ui::drawing::roundedRect(dc,field,COLOR_WHITE,fieldBorder(GetFocus()==GetDlgItem(h,IDC_PROMPT_EDIT),false),
                                 dialogPx(h,FIELD_DIAMETER),std::max(1,dialogPx(h,1)));
    }
}
LRESULT CALLBACK smallDialogInputProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR) {
    if(message==WM_NCDESTROY){RemoveWindowSubclass(h,smallDialogInputProc,id);return DefSubclassProc(h,message,w,l);}
    LRESULT result=DefSubclassProc(h,message,w,l);
    if((message==WM_SETFOCUS||message==WM_KILLFOCUS)&&IsWindow(GetParent(h)))InvalidateRect(GetParent(h),nullptr,FALSE);
    return result;
}
void paintSmallDialogCombo(HWND h,HDC dc) {
    RECT rect{};GetClientRect(h,&rect);
    rect.bottom=std::min((int)rect.bottom,(int)SendMessageW(h,CB_GETITEMHEIGHT,(WPARAM)-1,0)+dialogPx(h,5));
    bool focused=GetFocus()==h,hot=GetWindowLongPtrW(h,GWLP_USERDATA)!=0;
    ui::drawing::roundedRect(dc,rect,COLOR_WHITE,fieldBorder(focused,hot),
                             dialogPx(h,FIELD_DIAMETER),std::max(1,dialogPx(h,1)));
    wstring label=selectedComboText(h);
    auto font=(HFONT)SendMessageW(h,WM_GETFONT,0,0);auto oldFont=(HFONT)SelectObject(dc,font?font:gUiFont);
    SetBkMode(dc,TRANSPARENT);SetTextColor(dc,COLOR_PRIMARY);
    RECT textRect=rect;textRect.left+=dialogPx(h,12);textRect.right-=dialogPx(h,30);
    DrawTextW(dc,label.c_str(),-1,&textRect,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);SelectObject(dc,oldFont);
    HPEN arrow=CreatePen(PS_SOLID,std::max(1,dialogPx(h,1)),COLOR_SECONDARY);auto oldPen=(HPEN)SelectObject(dc,arrow);
    int cx=rect.right-dialogPx(h,16),cy=(rect.top+rect.bottom)/2;
    MoveToEx(dc,cx-dialogPx(h,4),cy-dialogPx(h,1),nullptr);LineTo(dc,cx,cy+dialogPx(h,3));LineTo(dc,cx+dialogPx(h,4),cy-dialogPx(h,1));
    SelectObject(dc,oldPen);DeleteObject(arrow);
}
LRESULT CALLBACK smallDialogComboProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR) {
    if(message==WM_ERASEBKGND)return 1;
    if(message==WM_PAINT){PAINTSTRUCT paint{};HDC dc=BeginPaint(h,&paint);paintSmallDialogCombo(h,dc);EndPaint(h,&paint);return 0;}
    if(message==WM_PRINT||message==WM_PRINTCLIENT){if(w)paintSmallDialogCombo(h,(HDC)w);return 0;}
    if(message==WM_MOUSEMOVE&&GetWindowLongPtrW(h,GWLP_USERDATA)==0){SetWindowLongPtrW(h,GWLP_USERDATA,1);TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,h,0};TrackMouseEvent(&track);InvalidateRect(h,nullptr,FALSE);}
    if(message==WM_MOUSELEAVE){SetWindowLongPtrW(h,GWLP_USERDATA,0);InvalidateRect(h,nullptr,FALSE);}
    if(message==WM_NCDESTROY){RemoveWindowSubclass(h,smallDialogComboProc,id);return DefSubclassProc(h,message,w,l);}
    LRESULT result=DefSubclassProc(h,message,w,l);
    if(message==WM_SETFOCUS||message==WM_KILLFOCUS||message==WM_ENABLE||message==WM_SETFONT||message==CB_SETCURSEL||message==WM_KEYDOWN||message==WM_LBUTTONUP)InvalidateRect(h,nullptr,FALSE);
    return result;
}
void paintSmallDialogButton(HWND h,HDC dc) {
    RECT rect{};GetClientRect(h,&rect);FillRect(dc,&rect,gSidebarBrush);
    bool primary=GetDlgCtrlID(h)==IDOK,pressed=(SendMessageW(h,BM_GETSTATE,0,0)&BST_PUSHED)!=0;
    bool hot=GetWindowLongPtrW(h,GWLP_USERDATA)!=0,focused=GetFocus()==h;
    const auto colors=buttonColors(primary ? ButtonVariant::Primary : ButtonVariant::Dialog,
                                   {hot,pressed,false,focused});
    const int stroke=std::max(1,dialogPx(h,1));
    ui::drawing::roundedRect(dc,rect,colors.fill,colors.border,dialogPx(h,BUTTON_DIAMETER),stroke);
    wchar_t label[64]{};GetWindowTextW(h,label,64);auto font=(HFONT)SendMessageW(h,WM_GETFONT,0,0);
    auto oldFont=(HFONT)SelectObject(dc,font?font:gUiFont);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,colors.text);
    DrawTextW(dc,label,-1,&rect,DT_CENTER|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);SelectObject(dc,oldFont);
    if(focused&&!(SendMessageW(h,WM_QUERYUISTATE,0,0)&UISF_HIDEFOCUS)){
        RECT ring=rect;InflateRect(&ring,-dialogPx(h,3),-dialogPx(h,3));
        ui::drawing::focusRing(dc,ring,primary?COLOR_WHITE:COLOR_ACCENT,dialogPx(h,FOCUS_DIAMETER),stroke);
    }
}
LRESULT CALLBACK smallDialogButtonProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR) {
    if(message==WM_PAINT){PAINTSTRUCT paint{};HDC dc=BeginPaint(h,&paint);paintSmallDialogButton(h,dc);EndPaint(h,&paint);return 0;}
    if(message==WM_PRINTCLIENT){paintSmallDialogButton(h,(HDC)w);return 0;}
    if(message==WM_MOUSEMOVE&&GetWindowLongPtrW(h,GWLP_USERDATA)==0){
        SetWindowLongPtrW(h,GWLP_USERDATA,1);TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,h,0};TrackMouseEvent(&track);InvalidateRect(h,nullptr,FALSE);
    }
    if(message==WM_MOUSELEAVE){SetWindowLongPtrW(h,GWLP_USERDATA,0);InvalidateRect(h,nullptr,FALSE);}
    if(message==WM_NCDESTROY){RemoveWindowSubclass(h,smallDialogButtonProc,id);return DefSubclassProc(h,message,w,l);}
    LRESULT result=DefSubclassProc(h,message,w,l);
    if((message==WM_SETFOCUS||message==WM_KILLFOCUS||message==WM_ENABLE||message==WM_KEYDOWN||message==WM_KEYUP||message==WM_LBUTTONDOWN||message==WM_LBUTTONUP)&&IsWindow(h))InvalidateRect(h,nullptr,FALSE);
    return result;
}
void destroySmallDialogState(HWND h){auto* state=smallDialogState(h);if(!state)return;SetWindowLongPtrW(h,GWLP_USERDATA,0);if(state->body)DeleteObject(state->body);if(state->heading)DeleteObject(state->heading);delete state;}
HWND createSmallDialog(const wchar_t* className,const wchar_t* title,void* data) {
    UINT dpi=uiDpi::forWindow(gWindow);DWORD style=WS_CAPTION|WS_SYSMENU|WS_CLIPCHILDREN;
    DWORD exStyle=WS_EX_DLGMODALFRAME|WS_EX_CONTROLPARENT;
    RECT frame{0,0,MulDiv(480,(int)dpi,96),MulDiv(194,(int)dpi,96)};
    uiDpi::adjustFrame(frame,style,exStyle,dpi);
    int width=frame.right-frame.left,height=frame.bottom-frame.top;RECT owner{};GetWindowRect(gWindow,&owner);
    return CreateWindowExW(exStyle,className,title,style,owner.left+(owner.right-owner.left-width)/2,owner.top+(owner.bottom-owner.top-height)/2,width,height,gWindow,nullptr,gInstance,data);
}

wstring promptProcResult;bool promptAccepted=false;
LRESULT CALLBACK promptProc(HWND h,UINT message,WPARAM w,LPARAM l) {
    if(message==WM_CREATE) {
        auto* values=(std::vector<wstring>*)((CREATESTRUCTW*)l)->lpCreateParams;
        SetWindowLongPtrW(h,GWLP_USERDATA,(LONG_PTR)new SmallDialogState{});
        CreateWindowW(L"STATIC",(*values)[1].c_str(),WS_CHILD|WS_VISIBLE,0,0,0,0,h,(HMENU)(INT_PTR)SMALL_DIALOG_LABEL,gInstance,nullptr);
        HWND edit=CreateWindowW(L"EDIT",(*values)[2].c_str(),WS_CHILD|WS_VISIBLE|WS_TABSTOP|ES_AUTOHSCROLL,0,0,0,0,h,(HMENU)(INT_PTR)IDC_PROMPT_EDIT,gInstance,nullptr);
        HWND accept=CreateWindowW(L"BUTTON",L"确定",WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_DEFPUSHBUTTON,0,0,0,0,h,(HMENU)IDOK,gInstance,nullptr);
        HWND cancel=CreateWindowW(L"BUTTON",L"取消",WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_PUSHBUTTON,0,0,0,0,h,(HMENU)IDCANCEL,gInstance,nullptr);
        SetWindowSubclass(edit,smallDialogInputProc,1,0);SetWindowSubclass(accept,smallDialogButtonProc,1,0);SetWindowSubclass(cancel,smallDialogButtonProc,1,0);
        updateSmallDialogFonts(h);layoutSmallDialog(h,false);SetFocus(edit);SendMessageW(edit,EM_SETSEL,0,-1);return 0;
    }
    if(message==WM_COMMAND&&(LOWORD(w)==IDOK||LOWORD(w)==IDCANCEL)&&(HIWORD(w)==BN_CLICKED||l==0)) {
        if(LOWORD(w)==IDOK){promptProcResult=trimWide(textOf(GetDlgItem(h,IDC_PROMPT_EDIT)));if(promptProcResult.empty()){MessageBoxW(h,L"名称不能为空。",L"FeatherApi",MB_OK|MB_ICONINFORMATION);SetFocus(GetDlgItem(h,IDC_PROMPT_EDIT));return 0;}promptAccepted=true;}DestroyWindow(h);return 0;
    }
    if(message==WM_DPICHANGED){RECT* suggested=(RECT*)l;SetWindowPos(h,nullptr,suggested->left,suggested->top,suggested->right-suggested->left,suggested->bottom-suggested->top,SWP_NOZORDER|SWP_NOACTIVATE);updateSmallDialogFonts(h);layoutSmallDialog(h,false);return 0;}
    if(message==WM_SIZE){layoutSmallDialog(h,false);return 0;}
    if(message==WM_ERASEBKGND)return 1;
    if(message==WM_PRINTCLIENT){paintSmallDialog(h,(HDC)w,false);return 0;}
    if(message==WM_PAINT){PAINTSTRUCT paint{};HDC dc=BeginPaint(h,&paint);paintSmallDialog(h,dc,false);EndPaint(h,&paint);return 0;}
    if(message==WM_CTLCOLORSTATIC||message==WM_CTLCOLOREDIT){SetBkMode((HDC)w,message==WM_CTLCOLORSTATIC?TRANSPARENT:OPAQUE);SetBkColor((HDC)w,COLOR_WHITE);SetTextColor((HDC)w,COLOR_PRIMARY);return (LRESULT)gWhiteBrush;}
    if(message==WM_NCDESTROY){destroySmallDialogState(h);return DefWindowProcW(h,message,w,l);}
    if(message==WM_CLOSE){DestroyWindow(h);return 0;}return DefWindowProcW(h,message,w,l);
}
bool prompt(const wstring& title,const wstring& message,const wstring& initial,wstring& result) {
    static bool registered=false;if(!registered){WNDCLASSW wc{};wc.hInstance=gInstance;wc.lpfnWndProc=promptProc;wc.lpszClassName=L"FeatherApiPrompt";wc.hbrBackground=gWhiteBrush;wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);RegisterClassW(&wc);registered=true;}
    std::vector<wstring> values{title,message,initial};promptAccepted=false;promptProcResult.clear();
    HWND dialog=createSmallDialog(L"FeatherApiPrompt",title.c_str(),&values);if(!dialog)return false;
    EnableWindow(gWindow,FALSE);ShowWindow(dialog,SW_SHOW);SetForegroundWindow(dialog);MSG msg;
    while(IsWindow(dialog)&&GetMessageW(&msg,nullptr,0,0)>0){if(!IsDialogMessageW(dialog,&msg)){TranslateMessage(&msg);DispatchMessageW(&msg);}}
    EnableWindow(gWindow,TRUE);SetForegroundWindow(gWindow);if(promptAccepted)result=promptProcResult;return promptAccepted;
}

LRESULT CALLBACK folderPickerProc(HWND h,UINT message,WPARAM w,LPARAM l) {
    if(message==WM_CREATE) {
        auto* context=(FolderPickerContext*)((CREATESTRUCTW*)l)->lpCreateParams;
        auto* state=new SmallDialogState{};state->folder=context;SetWindowLongPtrW(h,GWLP_USERDATA,(LONG_PTR)state);
        CreateWindowW(L"STATIC",L"选择目标目录",WS_CHILD|WS_VISIBLE,0,0,0,0,h,(HMENU)(INT_PTR)SMALL_DIALOG_LABEL,gInstance,nullptr);
        HWND combo=CreateWindowW(L"COMBOBOX",L"",WS_CHILD|WS_VISIBLE|WS_TABSTOP|CBS_DROPDOWNLIST|WS_VSCROLL,0,0,0,0,h,(HMENU)(INT_PTR)SMALL_DIALOG_COMBO,gInstance,nullptr);
        for(const auto& choice:*context->choices)SendMessageW(combo,CB_ADDSTRING,0,(LPARAM)choice.label.c_str());
        SendMessageW(combo,CB_SETCURSEL,0,0);
        SetWindowSubclass(combo,smallDialogComboProc,1,0);
        HWND accept=CreateWindowW(L"BUTTON",L"移动",WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_DEFPUSHBUTTON,0,0,0,0,h,(HMENU)IDOK,gInstance,nullptr);
        HWND cancel=CreateWindowW(L"BUTTON",L"取消",WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_PUSHBUTTON,0,0,0,0,h,(HMENU)IDCANCEL,gInstance,nullptr);
        SetWindowSubclass(accept,smallDialogButtonProc,1,0);SetWindowSubclass(cancel,smallDialogButtonProc,1,0);
        updateSmallDialogFonts(h);layoutSmallDialog(h,true);SetFocus(combo);return 0;
    }
    if(message==WM_COMMAND&&(LOWORD(w)==IDOK||LOWORD(w)==IDCANCEL)&&(HIWORD(w)==BN_CLICKED||l==0)) {
        auto* state=smallDialogState(h);auto* context=state?state->folder:nullptr;
        if(LOWORD(w)==IDOK&&context&&context->choices){
            int index=(int)SendMessageW(GetDlgItem(h,SMALL_DIALOG_COMBO),CB_GETCURSEL,0,0);
            if(index<0||index>=(int)context->choices->size()){
                MessageBoxW(h,L"请选择目标目录。",L"FeatherApi",MB_OK|MB_ICONINFORMATION);
                return 0;
            }
            context->selected=(*context->choices)[(size_t)index].folder;context->accepted=true;
        }
        DestroyWindow(h);return 0;
    }
    if(message==WM_DPICHANGED){RECT* suggested=(RECT*)l;SetWindowPos(h,nullptr,suggested->left,suggested->top,suggested->right-suggested->left,suggested->bottom-suggested->top,SWP_NOZORDER|SWP_NOACTIVATE);updateSmallDialogFonts(h);layoutSmallDialog(h,true);return 0;}
    if(message==WM_SIZE){layoutSmallDialog(h,true);return 0;}
    if(message==WM_ERASEBKGND)return 1;
    if(message==WM_PRINTCLIENT){paintSmallDialog(h,(HDC)w,true);return 0;}
    if(message==WM_PAINT){PAINTSTRUCT paint{};HDC dc=BeginPaint(h,&paint);paintSmallDialog(h,dc,true);EndPaint(h,&paint);return 0;}
    if(message==WM_CTLCOLORSTATIC||message==WM_CTLCOLORLISTBOX){SetBkMode((HDC)w,message==WM_CTLCOLORSTATIC?TRANSPARENT:OPAQUE);SetBkColor((HDC)w,COLOR_WHITE);SetTextColor((HDC)w,COLOR_PRIMARY);return (LRESULT)gWhiteBrush;}
    if(message==WM_NCDESTROY){destroySmallDialogState(h);return DefWindowProcW(h,message,w,l);}
    if(message==WM_CLOSE){DestroyWindow(h);return 0;}
    return DefWindowProcW(h,message,w,l);
}
bool pickFolder(const std::vector<FolderChoice>& choices,ApiFolder*& selected) {
    static bool registered=false;
    if(!registered){WNDCLASSW wc{};wc.hInstance=gInstance;wc.lpfnWndProc=folderPickerProc;wc.lpszClassName=L"FeatherApiFolderPicker";wc.hbrBackground=gWhiteBrush;wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);RegisterClassW(&wc);registered=true;}
    FolderPickerContext context{&choices,nullptr,false};
    HWND dialog=createSmallDialog(L"FeatherApiFolderPicker",L"移动接口",&context);if(!dialog)return false;
    EnableWindow(gWindow,FALSE);ShowWindow(dialog,SW_SHOW);SetForegroundWindow(dialog);MSG msg;
    while(IsWindow(dialog)&&GetMessageW(&msg,nullptr,0,0)>0){if(!IsDialogMessageW(dialog,&msg)){TranslateMessage(&msg);DispatchMessageW(&msg);}}
    EnableWindow(gWindow,TRUE);SetForegroundWindow(gWindow);if(context.accepted){selected=context.selected;return true;}return false;
}

HWND gOverflowList{};
bool gClosingOverflowRow=false;
void refreshRequestTabs() {
    if(gOverflowList&&!gClosingOverflowRow)DestroyWindow(gOverflowList);
    gRequestTabHot=gRequestTabCloseHot=-1;
    SendMessageW(gRequestTabs,WM_SETREDRAW,FALSE,0);
    TabCtrl_DeleteAllItems(gRequestTabs);
    HDC dc=GetDC(gRequestTabs);
    auto previousFont=SelectObject(dc,gUiFont);
    const int titleBudget=px(REQUEST_TAB_MAX_WIDTH)-2*px(REQUEST_TAB_HORIZONTAL_PADDING)-px(8);
    for(auto& tab:gTabs){
        const auto& shown=tab->caseSnapshot?*tab->caseSnapshot:*tab->request;
        tab->displayedDirty=tabDirty(*tab);
        wstring label=toWide(shown.method)+L" "+toWide(shown.name);
        int fit=0;SIZE extent{};
        // The native label sizes the hit target. The painter ellipsizes the original title.
        if(GetTextExtentExPointW(dc,label.c_str(),(int)label.size(),titleBudget,&fit,nullptr,&extent))
            label.resize(fit);
        TCITEMW item{};item.mask=TCIF_TEXT;item.pszText=label.data();
        TabCtrl_InsertItem(gRequestTabs,TabCtrl_GetItemCount(gRequestTabs),&item);
    }
    SelectObject(dc,previousFont);ReleaseDC(gRequestTabs,dc);
    if(gSelectedTab>=0)TabCtrl_SetCurSel(gRequestTabs,gSelectedTab);
    SendMessageW(gRequestTabs,WM_SETREDRAW,TRUE,0);InvalidateRect(gRequestTabs,nullptr,FALSE);

    PostMessageW(gWindow,WM_UPDATE_TAB_OVERFLOW,0,0);
}

void openRequest(ApiRequest* request,ApiRequestCase* requestCase,bool syncTree=true);
void positionRequestTabs() {
    if(!gRequestTabs||gRequestTabViewportWidth<=0)return;


    SetWindowPos(gRequestTabs,nullptr,gRequestTabViewportX-gTabClipStart,0,gRequestTabContentWidth,px(REQUEST_TAB_HEIGHT),SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOCOPYBITS);
    HRGN clip=CreateRectRgn(gTabClipStart,0,gTabClipStart+std::min(gTabClipWidth,gRequestTabViewportWidth),px(REQUEST_TAB_HEIGHT));if(!SetWindowRgn(gRequestTabs,clip,TRUE))DeleteObject(clip);
}
void updateTabOverflow() {
    if(!gRequestTabs||!gTabOverflow)return;
    HDC dc=GetDC(gRequestTabs);HFONT oldFont=dc?(HFONT)SelectObject(dc,gUiFont):nullptr;int contentWidth=0;
    for(int index=0;index<TabCtrl_GetItemCount(gRequestTabs);++index){TCITEMW item{};wchar_t text[512]{};item.mask=TCIF_TEXT;item.pszText=text;item.cchTextMax=512;TabCtrl_GetItem(gRequestTabs,index,&item);SIZE size{};if(dc)GetTextExtentPoint32W(dc,text,(int)wcslen(text),&size);contentWidth+=size.cx+px(2*REQUEST_TAB_HORIZONTAL_PADDING+8);}
    if(dc){SelectObject(dc,oldFont);ReleaseDC(gRequestTabs,dc);}
    int count=TabCtrl_GetItemCount(gRequestTabs);
    const bool crowded=count>0&&contentWidth>gRequestTabViewportWidth;
    int available=gRequestTabViewportWidth;
    int slots=std::max(1,available/px(150));
    bool overflow=crowded&&count>slots;
    if(overflow)available-=px(36);
    slots=std::min(count,std::max(1,available/px(150)));
    if(crowded&&slots>0){
        // Fit whole tabs across the row, including the last page of the strip.
        slots=std::max(slots,(available+px(REQUEST_TAB_MAX_WIDTH)-1)/px(REQUEST_TAB_MAX_WIDTH));
        slots=std::min(count,slots);
    }
    LONG_PTR style=GetWindowLongPtrW(gRequestTabs,GWL_STYLE);
    if(crowded!=bool(style&TCS_FIXEDWIDTH))
        SetWindowLongPtrW(gRequestTabs,GWL_STYLE,crowded?style|TCS_FIXEDWIDTH:style&~TCS_FIXEDWIDTH);
    int tabWidth=crowded?std::min(px(REQUEST_TAB_MAX_WIDTH),available/slots):0;
    SendMessageW(gRequestTabs,TCM_SETITEMSIZE,0,MAKELPARAM(tabWidth,px(REQUEST_TAB_HEIGHT-4)));
    gRequestTabContentWidth=std::max(gRequestTabViewportWidth,(crowded?tabWidth*count:contentWidth)+px(12));
    positionRequestTabs();
    if(HWND upDown=FindWindowExW(gRequestTabs,nullptr,UPDOWN_CLASSW,nullptr))ShowWindow(upDown,SW_HIDE);
    auto itemRect=[](int index){RECT r{};TabCtrl_GetItemRect(gRequestTabs,index,&r);return r;};
    gFirstVisibleTab=std::clamp(gFirstVisibleTab,0,std::max(0,count-1));
    if(!overflow)gFirstVisibleTab=0;
    else if(gSelectedTab>=0){
        gFirstVisibleTab=std::min(gFirstVisibleTab,gSelectedTab);
        RECT selected=itemRect(gSelectedTab);
        while(gFirstVisibleTab<gSelectedTab&&selected.right-itemRect(gFirstVisibleTab).left>available)
            ++gFirstVisibleTab;
        while(gFirstVisibleTab>0&&itemRect(count-1).right-itemRect(gFirstVisibleTab-1).left<=available)
            --gFirstVisibleTab;
    }
    gTabClipStart=count?itemRect(gFirstVisibleTab).left:0;
    gPastVisibleTab=gFirstVisibleTab;
    gTabClipWidth=0;
    while(gPastVisibleTab<count){
        int width=itemRect(gPastVisibleTab).right-gTabClipStart;
        if(width>available)break;
        gTabClipWidth=width;
        ++gPastVisibleTab;
    }
    if(overflow){
        SetWindowPos(gTabOverflow,nullptr,gRequestTabViewportX+gRequestTabViewportWidth-px(32),px(TAB_ACTION_TOP),
                     px(32),px(TAB_ACTION_HEIGHT),SWP_NOZORDER|SWP_NOACTIVATE);
    }
    ShowWindow(gTabOverflow,overflow?SW_SHOWNA:SW_HIDE);
    positionRequestTabs();
    RECT band{gRequestTabViewportX,0,gRequestTabViewportX+gRequestTabViewportWidth,px(REQUEST_TAB_HEIGHT)};
    InvalidateRect(gWindow,&band,TRUE);
    InvalidateRect(gRequestTabs,nullptr,FALSE);
}

std::vector<std::shared_ptr<TabState>> gOverflowRows;
std::shared_ptr<TabState> gMenuContext;
constexpr int OVERFLOW_CLOSE_WIDTH=34;
void showTabOverflow(bool focusList=true);
void refreshOverflowList(HWND list,int row,int top);

bool contextActionEnabled(int row) {
    auto it=std::find(gTabs.begin(),gTabs.end(),gMenuContext);
    if(it==gTabs.end())return false;
    if(row==1)return gTabs.size()>1;
    if(row==2)return it!=gTabs.begin();
    if(row==3)return it+1!=gTabs.end();
    return true;
}
void drawOverflowRow(const DRAWITEMSTRUCT& draw) {
    if(draw.itemID==(UINT)-1)return;
    RECT row=draw.rcItem;
    if(IsRectEmpty(&row))return;
    ui::drawing::PaintBuffer buffer(draw.hDC,row);
    HDC dc=buffer.context();
    int saved=SaveDC(dc);
    FillRect(dc,&row,gWhiteBrush);SetBkMode(dc,TRANSPARENT);
    if((draw.itemState&ODS_SELECTED)&&(!gMenuContext||contextActionEnabled(draw.itemID))){
        RECT hover=row;InflateRect(&hover,-px(4),-px(2));fillRoundRect(dc,hover,COLOR_HOVER,HOVER_DIAMETER);
    }
    RECT label=row;label.left+=px(14);label.right-=px(12);
    if(draw.itemID<gOverflowRows.size()){
        const auto& tab=*gOverflowRows[draw.itemID];
        const auto& request=tab.caseSnapshot?*tab.caseSnapshot:*tab.request;
        auto method=toWide(request.method);
        SelectObject(dc,gTreeMethodFont);SetTextColor(dc,methodStyle(method,false).text);
        SIZE extent{};GetTextExtentPoint32W(dc,method.c_str(),(int)method.size(),&extent);
        DrawTextW(dc,method.c_str(),-1,&label,DT_SINGLELINE|DT_VCENTER|DT_NOPREFIX);
        label.left+=extent.cx+px(7);label.right=row.right-px(OVERFLOW_CLOSE_WIDTH);
        SelectObject(dc,gUiFont);SetTextColor(dc,COLOR_PRIMARY);
        DrawTextW(dc,toWide(request.name).c_str(),-1,&label,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
        RECT cross=row;cross.left=label.right;SetTextColor(dc,COLOR_SECONDARY);
        DrawTextW(dc,L"×",1,&cross,DT_CENTER|DT_SINGLELINE|DT_VCENTER);
    }else{
        if(!gMenuContext&&draw.itemID==gOverflowRows.size()){RECT line=row;line.bottom=line.top+1;FillRect(dc,&line,gBorderBrush);}
        SelectObject(dc,gUiFont);SetTextColor(dc,gMenuContext&&!contextActionEnabled(draw.itemID)?COLOR_MENU_DISABLED:COLOR_SECONDARY);
        wchar_t text[32]{};SendMessageW(draw.hwndItem,LB_GETTEXT,draw.itemID,(LPARAM)text);
        DrawTextW(dc,text,-1,&label,DT_SINGLELINE|DT_VCENTER);
    }
    RestoreDC(dc,saved);
}
void activateOverflowRow(HWND h,int row,bool close) {
    if(row<0||row>=SendMessageW(h,LB_GETCOUNT,0,0))return;
    if(gMenuContext){
        if(!contextActionEnabled(row))return;
        int index=(int)(std::find(gTabs.begin(),gTabs.end(),gMenuContext)-gTabs.begin());
        constexpr int commands[]={IDM_TAB_CLOSE_ALL,IDM_TAB_CLOSE_OTHERS,IDM_TAB_CLOSE_LEFT,IDM_TAB_CLOSE_RIGHT};
        DestroyWindow(h);closeTabRange(index,commands[row]);SetFocus(gRequestTabs);return;
    }
    int action=row-(int)gOverflowRows.size();
    auto target=action<0?gOverflowRows[row]:nullptr;
    if(target&&close){
        auto it=std::find(gTabs.begin(),gTabs.end(),target);
        if(it==gTabs.end())return;
        int top=(int)SendMessageW(h,LB_GETTOPINDEX,0,0);
        SendMessageW(h,WM_SETREDRAW,FALSE,0);
        gClosingOverflowRow=true;
        closeTab((int)(it-gTabs.begin()));
        gClosingOverflowRow=false;
        if(gOverflowList==h)refreshOverflowList(h,row,top);
        return;
    }
    DestroyWindow(h);
    if(target){
        auto it=std::find(gTabs.begin(),gTabs.end(),target);
        if(it==gTabs.end())return;
        openRequest(target->request,target->requestCase);
    }else if(action==0)closeTab(gSelectedTab);
    else closeTabRange(gSelectedTab,action==1?IDM_TAB_CLOSE_OTHERS:IDM_TAB_CLOSE_ALL);
    SetFocus(gRequestTabs);
}
constexpr int TAB_POPUP_RADIUS=5;

HRGN tabPopupRegion(int width,int height) {
    const int diameter=2*px(TAB_POPUP_RADIUS);
    return CreateRoundRectRgn(0,0,width+1,height+1,diameter,diameter);
}

void paintTabPopupFrame(HWND window,HDC dc) {
    RECT bounds{};GetWindowRect(window,&bounds);
    OffsetRect(&bounds,-bounds.left,-bounds.top);
    HRGN outline=tabPopupRegion(bounds.right,bounds.bottom);
    int state=SaveDC(dc);
    ExtSelectClipRgn(dc,outline,RGN_AND);
    RECT top=bounds,bottom=bounds;
    top.bottom=px(TAB_POPUP_RADIUS);
    bottom.top=bounds.bottom-px(TAB_POPUP_RADIUS);
    FillRect(dc,&top,gWhiteBrush);FillRect(dc,&bottom,gWhiteBrush);
    FrameRgn(dc,outline,gBorderBrush,1,1);
    RestoreDC(dc,state);DeleteObject(outline);
}

LRESULT CALLBACK popupFrameProc(HWND h,UINT msg,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR){
    if(msg==WM_NCCALCSIZE){
        auto result=DefSubclassProc(h,msg,w,l);
        RECT* client=w?&reinterpret_cast<NCCALCSIZE_PARAMS*>(l)->rgrc[0]:reinterpret_cast<RECT*>(l);
        InflateRect(client,-1,-px(TAB_POPUP_RADIUS));
        return result;
    }
    if(msg==WM_NCPAINT||(msg==WM_PRINT&&(l&PRF_NONCLIENT))){
        auto result=DefSubclassProc(h,msg,w,l);
        HDC dc=msg==WM_PRINT?reinterpret_cast<HDC>(w):GetWindowDC(h);
        if(dc){paintTabPopupFrame(h,dc);if(msg==WM_NCPAINT)ReleaseDC(h,dc);}
        return result;
    }
    if(msg==WM_NCDESTROY)RemoveWindowSubclass(h,popupFrameProc,id);
    return DefSubclassProc(h,msg,w,l);
}

void applyPopupFrame(HWND list,int width,int height){
    SetWindowSubclass(list,popupFrameProc,1,0);
    SetWindowPos(list,nullptr,0,0,0,0,SWP_FRAMECHANGED|SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
    HRGN outline=tabPopupRegion(width,height);
    if(!SetWindowRgn(list,outline,TRUE))DeleteObject(outline);
}

LRESULT CALLBACK overflowListProc(HWND h,UINT msg,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR){
    if(msg==WM_TIMER&&w==1&&!gMenuContext&&!gClosingOverflowRow){
        POINT cursor{};RECT button{},list{};
        GetWindowRect(gTabOverflow,&button);GetWindowRect(h,&list);
        if(GetCursorPos(&cursor)&&!PtInRect(&button,cursor)&&!PtInRect(&list,cursor))DestroyWindow(h);
        return 0;
    }
    if(msg==WM_KILLFOCUS&&!gClosingOverflowRow){PostMessageW(h,WM_CLOSE,0,0);return 0;}
    if(msg==WM_KEYDOWN){
        if(w==VK_ESCAPE){HWND owner=gMenuContext?gRequestTabs:gTabOverflow;DestroyWindow(h);SetFocus(owner);return 0;}
        if(w==VK_RETURN||w==VK_DELETE){
            int row=(int)SendMessageW(h,LB_GETCURSEL,0,0);
            if(w==VK_RETURN||row<(int)gOverflowRows.size())activateOverflowRow(h,row,w==VK_DELETE);
            return 0;
        }
    }
    if(msg==WM_MOUSEMOVE||msg==WM_LBUTTONUP){
        auto hit=SendMessageW(h,LB_ITEMFROMPOINT,0,l);
        if(!HIWORD(hit)){
            int row=LOWORD(hit);
            if(msg==WM_MOUSEMOVE){
                if(row!=(int)SendMessageW(h,LB_GETCURSEL,0,0))SendMessageW(h,LB_SETCURSEL,row,0);
                return 0;
            }
            else{RECT r{};GetClientRect(h,&r);ReleaseCapture();activateOverflowRow(h,row,(short)LOWORD(l)>=r.right-px(OVERFLOW_CLOSE_WIDTH));return 0;}
        }
    }
    if(msg==WM_NCDESTROY){gOverflowList=nullptr;gMenuContext.reset();gOverflowRows.clear();RemoveWindowSubclass(h,overflowListProc,id);}
    return DefSubclassProc(h,msg,w,l);
}
void showTabList(RECT anchor,int context=-1,bool focusList=true,HWND reuse=nullptr) {
    if(gOverflowList&&!reuse){
        if(context<0){if(focusList){KillTimer(gOverflowList,1);SetFocus(gOverflowList);}return;}
        DestroyWindow(gOverflowList);
    }
    if(context>=0)gMenuContext=gTabs[context];
    else{
        gOverflowRows.clear();
        if(!IsWindowVisible(gTabOverflow)){if(reuse)DestroyWindow(reuse);return;}
        for(int i=0;i<(int)gTabs.size();++i)
            if(i<gFirstVisibleTab||i>=gPastVisibleTab)gOverflowRows.push_back(gTabs[i]);
        if(gOverflowRows.empty()){if(reuse)DestroyWindow(reuse);return;}
    }
    MONITORINFO monitor{sizeof(monitor)};GetMonitorInfoW(MonitorFromWindow(gWindow,MONITOR_DEFAULTTONEAREST),&monitor);
    RECT work=monitor.rcWork;int rowHeight=px(MENU_ROW_HEIGHT);
    int width=std::min<int>(px(context>=0?184:330),work.right-work.left);
    int space=std::max(anchor.top-work.top,work.bottom-anchor.bottom);
    int height=std::min<int>((context>=0?4:(int)gOverflowRows.size()+3)*rowHeight+2*px(TAB_POPUP_RADIUS),space);
    int x=std::clamp<int>(context>=0?anchor.left:anchor.right-width,work.left,work.right-width);
    int y=anchor.bottom+height<=work.bottom?anchor.bottom:anchor.top-height;
    HWND list=reuse?reuse:CreateWindowExW(WS_EX_TOOLWINDOW,L"LISTBOX",context>=0?L"标签操作":L"隐藏的接口标签",WS_POPUP|WS_VSCROLL|LBS_NOINTEGRALHEIGHT|LBS_OWNERDRAWFIXED|LBS_HASSTRINGS,
        x,y,width,height,gWindow,nullptr,gInstance,nullptr);
    if(!list){gMenuContext.reset();gOverflowRows.clear();return;}
    if(reuse){
        SendMessageW(list,LB_RESETCONTENT,0,0);
        SetWindowPos(list,nullptr,x,y,width,height,SWP_NOACTIVATE|SWP_NOZORDER);
    }else{gOverflowList=list;SetWindowSubclass(list,overflowListProc,1,0);applyFont(list);}
    SendMessageW(list,LB_SETITEMHEIGHT,0,rowHeight);
    for(const auto& tab:gOverflowRows){
        const auto& r=tab->caseSnapshot?*tab->caseSnapshot:*tab->request;
        auto label=toWide(r.method+" "+r.name);SendMessageW(list,LB_ADDSTRING,0,(LPARAM)label.c_str());
    }
    if(context>=0){
        for(const auto* action:{L"关闭全部标签页",L"关闭其他标签页",L"关闭左侧标签页",L"关闭右侧标签页"})
            SendMessageW(list,LB_ADDSTRING,0,(LPARAM)action);
    }else for(const auto* action:{L"关闭当前标签页",L"关闭其他标签页",L"关闭全部标签页"})
        SendMessageW(list,LB_ADDSTRING,0,(LPARAM)action);
    applyPopupFrame(list,width,height);
    if(!reuse){
        ShowWindow(list,focusList?SW_SHOW:SW_SHOWNOACTIVATE);
        if(focusList)SetFocus(list);else SetTimer(list,1,32,nullptr);
    }
}
void refreshOverflowList(HWND list,int row,int top){
    RECT anchor{};GetWindowRect(gTabOverflow,&anchor);
    showTabList(anchor,-1,false,list);
    if(gOverflowList!=list)return;
    int last=(int)gOverflowRows.size()-1;
    SendMessageW(list,LB_SETCURSEL,std::min(row,last),0);
    SendMessageW(list,LB_SETTOPINDEX,std::min(top,last),0);
    SendMessageW(list,WM_SETREDRAW,TRUE,0);
    RedrawWindow(list,nullptr,nullptr,RDW_INVALIDATE|RDW_FRAME|RDW_ERASE);
}
void showTabOverflow(bool focusList){RECT r{};GetWindowRect(gTabOverflow,&r);showTabList(r,-1,focusList);}
LRESULT CALLBACK tabOverflowProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR){
    if(message==WM_MOUSEMOVE&&!gMenuContext){
        showTabOverflow(false);
    }
    if(message==WM_NCDESTROY)RemoveWindowSubclass(h,tabOverflowProc,id);
    return DefSubclassProc(h,message,w,l);
}

LRESULT CALLBACK requestTabsProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR) {
    if(message==WM_ERASEBKGND)return 1;
    // Native tab controls do not send NM_CUSTOMDRAW. Keep their semantics and
    // geometry, but render both the screen and print path with our own strip.
    if(message==WM_PRINTCLIENT){paintRequestTabs(h,(HDC)w);return 0;}
    if(message==WM_PAINT){
        PAINTSTRUCT paint{};
        HDC dc=BeginPaint(h,&paint);
        if(!IsRectEmpty(&paint.rcPaint)){
            ui::drawing::PaintBuffer buffer(dc,paint.rcPaint);
            paintRequestTabs(h,buffer.context());
        }
        EndPaint(h,&paint);return 0;
    }
    if(message==WM_MOUSEMOVE){
        TCHITTESTINFO hit{};hit.pt={(short)LOWORD(l),(short)HIWORD(l)};int hot=TabCtrl_HitTest(h,&hit),closeHot=-1;
        if(hot>=0){RECT close=requestTabCloseRect(h,hot);if(PtInRect(&close,hit.pt))closeHot=hot;}
        if(hot!=gRequestTabHot||closeHot!=gRequestTabCloseHot){gRequestTabHot=hot;gRequestTabCloseHot=closeHot;InvalidateRect(h,nullptr,FALSE);}
        TRACKMOUSEEVENT tracking{sizeof(tracking),TME_LEAVE,h,0};TrackMouseEvent(&tracking);
    }
    if(message==WM_MOUSELEAVE||message==WM_ENABLE){gRequestTabHot=gRequestTabCloseHot=-1;InvalidateRect(h,nullptr,FALSE);}
    if(message==WM_LBUTTONDOWN){
        TCHITTESTINFO hit{};hit.pt={(short)LOWORD(l),(short)HIWORD(l)};int index=TabCtrl_HitTest(h,&hit);
        if(index>=0&&index==gRequestTabHot){RECT close=requestTabCloseRect(h,index);if(PtInRect(&close,hit.pt)){closeTab(index);return 0;}}
    }
    if(message==WM_CONTEXTMENU){
        POINT screen{(short)LOWORD(l),(short)HIWORD(l)},client=screen;
        int index=gSelectedTab;
        if(screen.x==-1&&screen.y==-1){
            if(index<0)return 0;RECT tab{};TabCtrl_GetItemRect(h,index,&tab);client={tab.left,tab.bottom};screen=client;ClientToScreen(h,&screen);
        }else{
            ScreenToClient(h,&client);TCHITTESTINFO hit{};hit.pt=client;index=TabCtrl_HitTest(h,&hit);if(index<0)return 0;
        }
        showTabList({screen.x,screen.y,screen.x,screen.y},index);return 0;
    }
    if(message==WM_NCDESTROY){gRequestTabHot=gRequestTabCloseHot=-1;RemoveWindowSubclass(h,requestTabsProc,id);}
    LRESULT result=DefSubclassProc(h,message,w,l);
    if(message==WM_SETFOCUS||message==WM_KILLFOCUS||message==WM_UPDATEUISTATE||message==TCM_SETCURSEL||message==TCM_SETCURFOCUS||message==WM_KEYDOWN||message==WM_LBUTTONDOWN)
        InvalidateRect(h,nullptr,FALSE);
    return result;
}

void paintEntryHeader(HWND header,HDC dc) {
    RECT client{};GetClientRect(header,&client);FillRect(dc,&client,gSidebarBrush);
    int saved=SaveDC(dc);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,COLOR_SECONDARY);SelectObject(dc,gUiFont);
    for(int column=1;column<=4;++column){
        RECT cell{};Header_GetItemRect(header,column,&cell);cell.left+=px(CELL_PADDING);cell.right-=px(CELL_PADDING);
        wchar_t text[32]{};HDITEMW item{};item.mask=HDI_TEXT;item.pszText=text;item.cchTextMax=(int)std::size(text);Header_GetItem(header,column,&item);
        DrawTextW(dc,text,-1,&cell,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
    }
    RECT line{client.left,client.bottom-1,client.right,client.bottom};FillRect(dc,&line,gBorderBrush);RestoreDC(dc,saved);
}
LRESULT CALLBACK entryHeaderProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR) {
    if(message==HDM_LAYOUT){
        LRESULT result=DefSubclassProc(h,message,w,l);auto layoutInfo=(HDLAYOUT*)l;
        layoutInfo->prc->top+=px(ENTRY_HEADER_HEIGHT)-layoutInfo->pwpos->cy;layoutInfo->pwpos->cy=px(ENTRY_HEADER_HEIGHT);return result;
    }
    if(message==WM_ERASEBKGND)return 1;
    if(message==WM_PAINT){PAINTSTRUCT paint{};HDC dc=BeginPaint(h,&paint);paintEntryHeader(h,dc);EndPaint(h,&paint);return 0;}
    if(message==WM_PRINTCLIENT){paintEntryHeader(h,(HDC)w);return 0;}
    if(message==WM_NCDESTROY)RemoveWindowSubclass(h,entryHeaderProc,id);
    return DefSubclassProc(h,message,w,l);
}
void updateEntryMetrics() {
    // A small image list sets the native row height, so painting, scrolling and
    // hit testing share the same geometry. The list view owns the final list.
    HIMAGELIST spacing=ImageList_Create(1,px(ENTRY_ROW_HEIGHT)-1,ILC_COLOR32,1,1);
    if(spacing){HIMAGELIST old=ListView_SetImageList(gKvList,spacing,LVSIL_SMALL);if(old)ImageList_Destroy(old);}
    applyFont(ListView_GetHeader(gKvList));
    SetWindowPos(gKvList,nullptr,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE|SWP_FRAMECHANGED);
}
void addListColumns(HWND list,bool enabled) {
    ListView_DeleteAllItems(list);while(ListView_DeleteColumn(list,0));
    auto insertColumn=[&](int index,const wchar_t* text,int width,int format=LVCFMT_LEFT){
        LVCOLUMNW column{};column.mask=LVCF_TEXT|LVCF_WIDTH|LVCF_SUBITEM|LVCF_FMT;column.iSubItem=index;column.pszText=(LPWSTR)text;column.cx=width;column.fmt=format;ListView_InsertColumn(list,index,&column);
    };
    if(enabled){insertColumn(0,L"",px(38),LVCFMT_CENTER);insertColumn(1,L"名称",px(170));insertColumn(2,L"值",px(220));insertColumn(3,L"类型",px(130));insertColumn(4,L"说明",px(260));insertColumn(5,L"",px(42),LVCFMT_CENTER);int order[]{0,1,2,3,4,5};ListView_SetColumnOrderArray(list,6,order);}
    else {insertColumn(0,L"Key",px(210));insertColumn(1,L"Value",px(420));int order[]{0,1};ListView_SetColumnOrderArray(list,2,order);}
}
void resizeEntryColumns(HWND list,bool enabled) {
    RECT client{};GetClientRect(list,&client);int contentWidth=std::max(px(120),(int)client.right-px(2));
    if(enabled){int checkWidth=px(40),deleteWidth=px(36),typeWidth=px(100),available=std::max(px(300),contentWidth-checkWidth-deleteWidth-typeWidth);int keyWidth=available*36/100,valueWidth=available*31/100;ListView_SetColumnWidth(list,0,checkWidth);ListView_SetColumnWidth(list,1,keyWidth);ListView_SetColumnWidth(list,2,valueWidth);ListView_SetColumnWidth(list,3,typeWidth);ListView_SetColumnWidth(list,4,available-keyWidth-valueWidth);ListView_SetColumnWidth(list,5,deleteWidth);}
    else {int available=std::max(px(90),contentWidth);ListView_SetColumnWidth(list,0,available/2);ListView_SetColumnWidth(list,1,available-available/2);}
}
void fillEntryList(HWND list,const std::vector<KeyValueEntry>& entries,bool enabled=true) {
    bool previousLoading=gLoadingEntryList;gLoadingEntryList=true;
    if(list==gKvList)gEntryHotRow=gEntryHotColumn=-1;
    ListView_DeleteAllItems(list);
    int row=0;
    for(const auto& entry:entries){if(enabled&&entry.key.empty()&&entry.value.empty()&&entry.type.empty()&&entry.description.empty())continue;wstring key=toWide(entry.key),value=toWide(entry.value),type=toWide(entry.type),description=toWide(entry.description);LVITEMW item{};item.mask=LVIF_TEXT;item.iItem=row;item.pszText=(LPWSTR)(enabled?L"":key.c_str());ListView_InsertItem(list,&item);
        int offset=enabled?1:0;if(enabled){ListView_SetCheckState(list,row,entry.enabled);ListView_SetItemText(list,row,offset,(LPWSTR)key.c_str());}ListView_SetItemText(list,row,offset+1,(LPWSTR)value.c_str());if(enabled){ListView_SetItemText(list,row,3,(LPWSTR)type.c_str());ListView_SetItemText(list,row,4,(LPWSTR)description.c_str());}++row;}
    if(enabled){LVITEMW item{};item.mask=LVIF_TEXT;item.iItem=row;item.pszText=(LPWSTR)L"";ListView_InsertItem(list,&item);ListView_SetCheckState(list,row,TRUE);}
    gLoadingEntryList=previousLoading;
}
std::vector<KeyValueEntry> readEntryList(HWND list,bool enabled=true) {
    std::vector<KeyValueEntry> result;int count=ListView_GetItemCount(list);
    for(int i=0;i<count;++i){KeyValueEntry entry;entry.enabled=true;int offset=enabled?1:0;if(enabled)entry.enabled=ListView_GetCheckState(list,i)!=FALSE;
        entry.key=toUtf8(listCellText(list,i,offset));entry.value=toUtf8(listCellText(list,i,offset+1));if(enabled){entry.type=toUtf8(listCellText(list,i,3));entry.description=toUtf8(listCellText(list,i,4));}if(!enabled||!entry.key.empty()||!entry.value.empty()||!entry.type.empty()||!entry.description.empty())result.push_back(std::move(entry));}
    return result;
}

string effectiveRequestUrl(const ApiRequest& request) {
    ParsedUrlQuery draft=parseUrlQuery(request.url);
    if(draft.hasQuery&&!draft.complete)return request.url;
    RequestSnapshot snapshot; snapshot.url=request.url;snapshot.query=request.query;
    return buildRequestUrl(snapshot);
}
void showEffectiveRequestUrl(const ApiRequest& request) {
    string address=effectiveRequestUrl(request);
    auto env=gData.environmentHosts.find(gData.activeEnvironment);
    if(env!=gData.environmentHosts.end()){
        auto resolved=resolveEnvironmentUrl(address,env->second);
        if(!resolved.empty())address=resolved.substr(env->second.size());
    }
    wstring effective=toWide(address);if(textOf(gUrl)==effective)return;
    bool wasLoading=gLoadingEditor;gLoadingEditor=true;setText(gUrl,effective);gLoadingEditor=wasLoading;
}
void syncQueryList(const std::vector<KeyValueEntry>& previous,const std::vector<KeyValueEntry>& current) {
    const int count=ListView_GetItemCount(gKvList);
    // The final editable placeholder has no corresponding model row.
    if (!gCellEditor && previous.size()==current.size() && count==(int)previous.size()+1) {
        const bool loading=gLoadingEntryList;
        gLoadingEntryList=true;
        for (size_t i=0; i<previous.size(); ++i) {
            const auto& before=previous[i];
            const auto& after=current[i];
            if (before.enabled!=after.enabled) ListView_SetCheckState(gKvList,(int)i,after.enabled);
            auto update=[&](int column,const string& oldText,const string& newText) {
                if (oldText==newText) return;
                auto value=toWide(newText);
                ListView_SetItemText(gKvList,(int)i,column,value.data());
            };
            update(1,before.key,after.key);
            update(2,before.value,after.value);
            update(3,before.type,after.type);
            update(4,before.description,after.description);
        }
        gLoadingEntryList=loading;
        return;
    }
    fillEntryList(gKvList,current);
    if ((count<=1)!=(ListView_GetItemCount(gKvList)<=1) && !gData.requestPanelHeightManual) {
        RECT client{};GetClientRect(gWindow,&client);layout(client.right,client.bottom);
    }
}
void acceptEditedUrl(const wstring& visible,ApiRequest& request) {
    // Cell edits are committed to the model before URL editing begins. Comparing
    // model rows avoids four synchronous ListView reads per row per keystroke.
    std::vector<KeyValueEntry> previous;
    if (gEditorPage==0) previous=request.query;
    updateRequestUrl(request, toUtf8(visible));
    if (!gRenderedSearch.empty() && selectedTab() && !selectedTab()->requestCase)
        gSidebar.markEdited(&request);
    if (gEditorPage==0) syncQueryList(previous,request.query);
}

// The active tab owns the editor until saveEditor flushes it. Coalesce typing
// and undo notifications, but never let an operation consume a stale draft.
void syncBodyDraft(TabState& tab, bool forceRead = false) {
    if (gLoadingEditor || (!tab.bodyPending && !forceRead) || gBodyOwner.lock().get() != &tab) return;
    auto& request = tab.caseSnapshot ? *tab.caseSnapshot : *tab.request;
    auto text = textOf(gBody);
    if (gBodyShowsNuls) codeEditor::unescapeBodyNuls(text);
    request.body = toUtf8(text);
    tab.bodyPending = false;
}
void saveEditor(bool updateBodyType=true) {
    if(gLoadingEditor)return;auto tab=selectedTab();if(!tab)return;auto& r=tab->caseSnapshot?*tab->caseSnapshot:*tab->request;
    string previousMethod=r.method;wstring method=trimWide(textOf(gMethod));if(!method.empty())r.method=toUtf8(method);
    if (updateBodyType) {
        const int type = (int)SendMessageW(gBodyType, CB_GETCURSEL, 0, 0);
        const char* types[] = {"None","JSON","Form URL Encoded","Multipart Form Data","Raw"};
        if (type >= 0 && type < 5) r.bodyType = types[type];
    }
    // Rich Edit sends EN_CHANGE for edits, undo and redo. Only the fallback
    // multiline EDIT needs a full read after programmatic text changes.
    syncBodyDraft(*tab, !gRichEditModule);
    if(gEditorPage==0){auto entries=readEntryList(gKvList);if(!sameEntries(r.query,entries)){
        ParsedUrlQuery draft=parseUrlQuery(r.url);
        if(draft.hasQuery&&!draft.complete){
            size_t queryAt=r.url.find('?'),fragmentAt=r.url.find('#');
            r.url=r.url.substr(0,queryAt)+(fragmentAt==string::npos?string():r.url.substr(fragmentAt));
            if (!gRenderedSearch.empty() && !tab->requestCase) gSidebar.markEdited(&r);
        }
        bool heightChanged=r.query.empty()!=entries.empty()&&!gData.requestPanelHeightManual;
        r.query=std::move(entries);showEffectiveRequestUrl(r);
        if(heightChanged){RECT client{};GetClientRect(gWindow,&client);layout(client.right,client.bottom);}
    }}
    else if(gEditorPage==1)r.headers=readEntryList(gKvList);else if(gEditorPage==2&&(r.bodyType=="Form URL Encoded"||r.bodyType=="Multipart Form Data"))r.formFields=readEntryList(gKvList);
    if (previousMethod != r.method) {
        if (!gRenderedSearch.empty() && !tab->requestCase) gSidebar.markEdited(&r);
        refreshRequestTabs();
    }
}
void includeTab(SaveSelection& selection, const TabState& tab) {
    if (tab.requestCase) selection.cases.insert(tab.requestCase->id);
    else selection.requests.insert(tab.request->id);
}

// Case tabs edit a separate request snapshot. Only expose the requested
// snapshots to the transaction. On failure the drafts stay in their tabs.
using StagedCases = std::vector<std::pair<ApiRequestCase*, ApiRequestCase>>;
StagedCases stageCases(const SaveSelection& selection) {
    StagedCases originals;
    for (const auto& tab : gTabs) {
        auto* item = tab->requestCase;
        if (!item || (!selection.all && !selection.cases.count(item->id))) continue;
        ApiRequestCase draft;
        draft.id = item->id;
        RequestContent::copyFields(*tab->caseSnapshot,draft);
        draft.responseSummary = toUtf8(tab->responseSummary);
        draft.responseBody = tab->responseBody;
        draft.responseHeaders = tab->responseHeaders;
        originals.emplace_back(item, std::move(*item));
        *item = std::move(draft);
    }
    return originals;
}

void unstageCases(StagedCases& originals) {
    for (auto& [item, previous] : originals) *item = std::move(previous);
}

const ResponseBody* cachedResponse(const ResponseBody& source) {
    // A save can rebind a view's source to a new reader without replacing
    // its bytes. Only an exact source snapshot identifies those bytes.
    for (const auto* view : {&gResponseView, &gCachedView})
        if (view->source.sameSnapshot(source) && !view->body.pending()) return &view->body;
    return nullptr;
}

struct ConflictExportRows {
    StagedCases drafts;
    std::vector<std::pair<ResponseBody*, ResponseBody>> readers;

    explicit ConflictExportRows(const SaveSelection& selection) : drafts(stageCases(selection)) {}
    ConflictExportRows(const ConflictExportRows&) = delete;
    ConflictExportRows& operator=(const ConflictExportRows&) = delete;

    // A second window can invalidate a SQLite revision after we displayed
    // it. Unopened copies of the case can share that same reader as well.
    void reuseResponses(ApiFolder& folder) {
        for (auto& request : folder.requests) for (auto& item : request->cases) {
            auto& body = item->responseBody;
            if (!body.pending()) continue;
            if (const auto* cached = cachedResponse(body)) {
                readers.emplace_back(&body, body);
                body = *cached;
            }
        }
        for (auto& child : folder.children) reuseResponses(*child);
    }
    ~ConflictExportRows() {
        for (auto& [body, reader] : readers) *body = std::move(reader);
        unstageCases(drafts);
    }
};

ConflictCopyResult exportDrafts(ConflictCopyMode mode) {
    // A save can finish while newer edits are still waiting for the typing timer.
    commitCellEditor();
    saveEditor();
    SaveSelection all;
    all.all = true;
    ConflictExportRows rows(all);
    for (auto& root : gData.folders) rows.reuseResponses(*root);
    return gServices.exportConflictCopy(gData, mode);
}

void offerConflictCopy() {
    SavePromptScope promptScope;
    TASKDIALOG_BUTTON buttons[]={{IDYES,L"另存副本"},{IDCANCEL,L"返回编辑"}};
    TASKDIALOGCONFIG config{};config.cbSize=sizeof(config);config.hwndParent=gWindow;
    config.pszWindowTitle=L"保存冲突";config.pszMainIcon=TD_WARNING_ICON;
    config.pszMainInstruction=L"磁盘上的工作区已被修改或删除";
    config.pszContent=L"本次保存已停止。可以将整个工作区（包括所有未保存的标签）另存为独立的 JSON 文件，再重新打开工作区核对内容。";
    config.dwFlags=TDF_ALLOW_DIALOG_CANCELLATION|TDF_POSITION_RELATIVE_TO_WINDOW;
    config.cButtons=2;config.pButtons=buttons;config.nDefaultButton=IDCANCEL;
    int choice=IDCANCEL;
    if(FAILED(gServices.showTaskDialog(&config,&choice,nullptr,nullptr)) || choice!=IDYES)return;
    auto result=exportDrafts(ConflictCopyMode::Complete);
    if(result.path.empty() && !result.missingResponseIds.empty()){
        // A missing revision must never silently turn a complete copy into a partial one.
        buttons[0].pszButtonText=L"导出草稿";
        config.pszMainInstruction=L"部分用例的原响应已无法读取";
        config.pszContent=L"未生成完整副本。可以另存所有接口、用例和草稿，保留仍可读取的响应，并在 JSON 中列出缺少响应正文的用例。原工作区不会改变。";
        choice=IDCANCEL;
        if(FAILED(gServices.showTaskDialog(&config,&choice,nullptr,nullptr)) || choice!=IDYES)return;
        result=exportDrafts(ConflictCopyMode::Drafts);
    }
    config.pButtons=nullptr;
    config.cButtons=0;
    config.dwCommonButtons=TDCBF_OK_BUTTON;
    config.nDefaultButton=IDOK;
    wstring details;
    if(result.path.empty()){
        config.pszMainInstruction=L"无法写入副本，草稿仍保留在当前窗口";
        details=L"请检查目录权限和可用磁盘空间。";
    }else if(!result.missingResponseIds.empty()){
        config.pszMainInstruction=L"已导出草稿，部分响应正文缺失";
        details=std::to_wstring(result.missingResponseIds.size())+
            L" 个用例缺少响应正文。用例 ID 已列在 JSON 的 MissingResponseCaseIds 中。\r\n"+result.path;
    }else{
        config.pszMainIcon=TD_INFORMATION_ICON;
        config.pszMainInstruction=L"已保存副本，原工作区保持不变";
        details=result.path;
    }
    config.pszContent=details.c_str();
    gServices.showTaskDialog(&config,&choice,nullptr,nullptr);
}

// A worker only sees its own rows and layout. The editor is free to change,
// including HTTP completions, while the SQLite transaction is in flight.
struct SaveJob {
    SaveSelection selection;
    AppData layout;
    std::vector<std::unique_ptr<ApiRequest>> requests;
    std::vector<std::unique_ptr<ApiRequestCase>> cases;
    SavePlan plan;
    std::weak_ptr<TabState> owner;
    std::future<WorkspaceSave> work;

    SaveJob(SaveSelection selected, SavePlan changes)
        :selection(std::move(selected)),plan(std::move(changes)),owner(selectedTab()){
        layout.sidebarWidth=gData.sidebarWidth;
        layout.requestPanelHeight=gData.requestPanelHeight;
        layout.requestPanelHeightManual=gData.requestPanelHeightManual;
        // SQLite only needs expansion flags from the tree. The complete
        // post-save hierarchy, when changed, is already in delta.catalog.
        const auto capture=[&](const auto& self,const ApiFolder& source)->void{
            auto folder=std::make_unique<ApiFolder>();
            folder->id=source.id;
            folder->expanded=source.expanded;
            layout.folders.push_back(std::move(folder));
            for(const auto& child:source.children)self(self,*child);
        };
        for(const auto& root:gData.folders)capture(capture,*root);
        for(auto& row:plan.delta.requests){
            auto copy=std::make_unique<ApiRequest>();
            copy->id=row->id;
            RequestContent::copyFields(*row,*copy);
            row=copy.get();
            requests.push_back(std::move(copy));
        }
        for(auto& candidate:plan.candidates){
            cases.push_back(std::make_unique<ApiRequestCase>(*candidate.row));
            candidate.row=cases.back().get();
        }
    }
};
std::unique_ptr<SaveJob> gPendingSave;
std::deque<std::unique_ptr<SaveJob>> gQueuedSaves;

void acceptCommittedRows(const SavePlan& plan){
    acceptSave(gSavedContent,plan.delta);
    if(plan.candidates.empty())return;
    if(gServices.storedResponse){
        for(const auto& change:plan.delta.cases)if(change.raw || change.pretty){
            const auto& id=change.row->id;
            gSavedContent.cases.at(id).responseBody=gServices.storedResponse(id);
        }
    }
    // Even an exact replay filtered out of the SQL update must release its
    // fresh bytes and share the existing reader again.
    std::unordered_map<string,const ApiRequestCase*> submittedRows;
    for(const auto& candidate:plan.candidates)submittedRows.emplace(candidate.row->id,candidate.row);
    const auto visit=[&](const auto& self,ApiFolder& folder)->void{
        for(auto& request:folder.requests)for(auto& item:request->cases){
            const auto found=submittedRows.find(item->id);
            if(found==submittedRows.end())continue;
            const auto submitted=found->second->responseBody;
            const auto& baseline=gSavedContent.cases.at(item->id);
            // The tab owns subsequent edits. Never replace a newer HTTP
            // result or a rename made after the save snapshot was taken.
            auto name=item->name;
            baseline.apply(*item);
            item->name=std::move(name);
            for(auto& tab:gTabs)if(tab->requestCase==item.get() &&
                tab->responseBody.sameSnapshot(submitted)){
                for(auto* view:{&gResponseView,&gCachedView})
                    if(view->owner.lock()==tab && view->source.sameSnapshot(tab->responseBody))
                        view->source=baseline.responseBody;
                tab->responseBody=baseline.responseBody;
            }
        }
        for(auto& child:folder.children)self(self,*child);
    };
    for(auto& root:gData.folders)visit(visit,*root);
}

bool reportSave(WorkspaceSave result,const SaveSelection& selection,bool feedback,
                const std::shared_ptr<TabState>& owner){
    // Search membership follows the displayed drafts, even after a failed
    // save or a URL edit that reverted to its last persisted value.
    refreshSidebar();
    if(result==WorkspaceSave::Saved){
        gSaveFailed=false;updateDirtyStatus();
        for(auto& tab:gTabs)if(!tab->saveError.empty()){
            if (!selection.all && !(tab->requestCase ? selection.cases.count(tab->requestCase->id)
                                                     : selection.requests.count(tab->request->id))) continue;
            tab->saveError.clear();
            refreshValidation(*tab);
        }
        if(feedback && owner==selectedTab() && (!owner || !tabDirty(*owner)))showSaveFeedback(true);
        else setText(gSave,L"保存");
        return true;
    }
    gSaveFailed=true;updateDirtyStatus();showSaveFeedback(false);
    wstring message=L"保存失败：无法写入本地数据文件，请检查文件占用和目录权限。";
    if(result==WorkspaceSave::Conflict)message=L"保存失败：工作区已在其他位置更改，当前编辑已保留。";
    if(result==WorkspaceSave::BackupFailed)message=L"保存失败：无法备份原工作区，请检查文件占用和磁盘空间。";
    if(owner){
        owner->saveError=message;
        refreshValidation(*owner);
    }
    if(result==WorkspaceSave::Conflict)offerConflictCopy();
    else if(!selectedTab())MessageBoxW(gWindow,message.c_str(),L"保存失败",MB_OK|MB_ICONWARNING);
    return false;
}
bool startSave(std::unique_ptr<SaveJob> job){
    try{
        job->work=std::async(std::launch::async,[snapshot=job.get(),save=gServices.saveChanges]{
            snapshot->plan.compareResponses();
            return save(snapshot->layout,snapshot->plan.delta);
        });
    }catch(const std::exception&){
        gQueuedSaves.clear();
        return reportSave(WorkspaceSave::Failed,job->selection,false,job->owner.lock());
    }
    gPendingSave=std::move(job);
    KillTimer(gWindow,SAVE_FEEDBACK_TIMER);
    setText(gSave,L"保存中");
    return true;
}

bool finishSave(bool wait=true){
    while(gPendingSave){
        if(!wait && gPendingSave->work.wait_for(std::chrono::milliseconds(0))!=std::future_status::ready)
            return false;
        auto job=std::move(gPendingSave);
        auto result=WorkspaceSave::Failed;
        try {result=job->work.get();}catch(const std::exception&){}
        if(result==WorkspaceSave::Saved)acceptCommittedRows(job->plan);
        else gQueuedSaves.clear(); // Later deltas rely on this commit. All drafts stay in the editor.
        if(gQueuedSaves.empty())KillTimer(gWindow,SAVE_CHECK_TIMER);
        if(!reportSave(result,job->selection,gQueuedSaves.empty(),job->owner.lock()))
            return false;
        if(gQueuedSaves.empty())break;
        auto next=std::move(gQueuedSaves.front());
        gQueuedSaves.pop_front();
        if(!startSave(std::move(next))){
            KillTimer(gWindow,SAVE_CHECK_TIMER);
            return false;
        }
        if(!wait)return false;
    }
    return true;
}
bool saveSelection(SaveSelection selection,bool feedback,bool background=false){
    if(!workspaceReady())return false;
    if(!background)finishSave();
    if(gCellEditor)commitCellEditor();saveEditor();syncVisibleFolderExpansionState();
    if(!gServices.saveChanges)selection.all=true;
    auto drafts=stageCases(selection);
    std::vector<const SavePlan*> pending;
    if(gPendingSave){
        // A structural save can implicitly create a case's parent. Keep that
        // exact snapshot even if the next Ctrl+S targets the very same case.
        if(!gQueuedSaves.empty() && !gQueuedSaves.back()->plan.delta.catalog){
            const auto& last=gQueuedSaves.back()->selection;
            if(last.all==selection.all && last.requests==selection.requests && last.cases==selection.cases)
                gQueuedSaves.pop_back();
        }
        pending.push_back(&gPendingSave->plan);
        for(const auto& queued:gQueuedSaves)pending.push_back(&queued->plan);
    }
    auto plan=prepareSave(gData,gSavedContent,selection,pending);
    // Even a queued save with no row changes must check the SQLite catalog
    // version and capture the layout at the time of submission.
    if(background && gServices.saveChanges){
        auto job=std::make_unique<SaveJob>(std::move(selection),std::move(plan));
        unstageCases(drafts);
        if(gPendingSave){
            gQueuedSaves.push_back(std::move(job));
            return true;
        }
        if(!startSave(std::move(job)))return false;
        if(!SetTimer(gWindow,SAVE_CHECK_TIMER,30,nullptr))return finishSave();
        return true;
    }
    // Closing, importing and Save Case require the result before proceeding.
    plan.compareResponses();
    const auto result=gServices.saveChanges?gServices.saveChanges(gData,plan.delta):gServices.saveData(gData);
    if(result==WorkspaceSave::Saved)acceptCommittedRows(plan);
    else unstageCases(drafts);
    return reportSave(result,selection,feedback,selectedTab());
}
bool saveNow(bool feedback=false,bool background=false) {
    SaveSelection selection;
    if (const auto tab = selectedTab()) includeTab(selection, *tab);
    return saveSelection(std::move(selection),feedback,background);
}
bool saveAll(bool background=false) {
    SaveSelection selection;
    selection.all = true;
    return saveSelection(std::move(selection),true,background);
}
void saveShortcut() {
    if(GetKeyState(VK_SHIFT)<0)saveAll(true);
    else saveNow(true,true);
}
void scheduleSave() {
    SetTimer(gWindow,DIRTY_TIMER,120,nullptr);
}
void markCatalogUnsaved(){setSaveStatus(L"未保存");}
bool ensureBodyEditor(const std::shared_ptr<TabState>& tab, const string& body) {
    if (gBodyOwner.lock() == tab) return true;
    // WM_SETTEXT can synchronously report EN_CHANGE. Bind only after the
    // replacement succeeds, including for the plain EDIT fallback.
    const bool loading = gLoadingEditor;
    gLoadingEditor = true;
    auto text = toWide(body);
    const bool showsNuls = body.find('\0') != string::npos;
    if (showsNuls) codeEditor::escapeBodyNuls(text);
    const auto loaded = SetWindowTextW(gBody, text.c_str());
    gLoadingEditor = loading;
    if (!loaded) return false;
    gBodyShowsNuls = showsNuls;
    gBodyOwner = tab;
    updateBodyAppearance();
    return true;
}

void showEditorPage() {
    auto tab=selectedTab();if(!tab)return;auto& r=tab->caseSnapshot?*tab->caseSnapshot:*tab->request;bool formBody=r.bodyType=="Form URL Encoded"||r.bodyType=="Multipart Form Data";bool listPage=gEditorPage<2||(gEditorPage==2&&formBody);
    if(!listPage&&gCellEditor)commitCellEditor();
    setVisible(gKvList,listPage);
    const bool textPage = gEditorPage == 2 && r.bodyType != "None" && !formBody;
    const bool bodyText = textPage && ensureBodyEditor(tab, r.body.text());
    const bool jsonBody = bodyText && r.bodyType == "JSON";
    const bool placeholder = gEditorPage == 2 && !formBody && !bodyText;
    if (placeholder) setText(gBodyNone, textPage ? L"请求体载入失败，原内容已保留。请重新打开 Body 页。" : L"当前请求不发送请求体。");
    setVisible(gBodyType,gEditorPage==2);setVisible(gFormat,jsonBody);setVisible(gCompress,jsonBody);
    setVisible(gBody,bodyText);setVisible(gBodyNone,placeholder);
    if(gEditorPage==0)fillEntryList(gKvList,r.query);else if(gEditorPage==1)fillEntryList(gKvList,r.headers);else if(formBody)fillEntryList(gKvList,r.formFields);
    if(listPage)ListView_SetItemState(gKvList,-1,0,LVIS_SELECTED|LVIS_FOCUSED);
    RECT client{};GetClientRect(gWindow,&client);layout((int)client.right,(int)client.bottom);
}
void captureView() {
    auto tab=gDisplayedTab.lock();if(!tab)return;
    tab->editorPage=gEditorPage;tab->responsePage=gResponsePage;
    tab->findVisible=gResponseFindVisible;tab->findQuery=gResponseFindQuery;tab->findPosition=gResponseFindPosition;
    tab->findStatus=textOf(gFindStatus);
    if(gResponsePage!=0 || gResponseView.owner.lock()!=tab)return;
    SendMessageW(gResponseBody,EM_GETSEL,(WPARAM)&tab->selectionStart,(LPARAM)&tab->selectionEnd);
    tab->firstVisibleLine=(int)SendMessageW(gResponseBody,EM_GETFIRSTVISIBLELINE,0,0);
    tab->horizontalScroll=GetScrollPos(gResponseBody,SB_HORZ);
    if(gRichEditModule)SendMessageW(gResponseBody,EM_GETSCROLLPOS,0,(LPARAM)&tab->responseScroll);
}
wstring codeEditorText(HWND editor) {
    return gRichEditModule ? codeEditor::richText(editor) : textOf(editor);
}
wstring responseText(){return codeEditorText(gResponseBody);}
void updateCodeEditorInsets(HWND editor) {
    RECT rect{};GetClientRect(editor,&rect);
    rect.left+=px(EDITOR_PADDING_X);rect.top+=px(EDITOR_PADDING_Y);rect.right=std::max(rect.left+1,rect.right-px(EDITOR_PADDING_X));rect.bottom=std::max(rect.top+1,rect.bottom-px(EDITOR_PADDING_Y));
    SendMessageW(editor,EM_SETRECTNP,0,(LPARAM)&rect);
}
template<class Text>
bool highlightJson(const Text& value) {
    size_t separators=0;
    for(auto c:value)if((c==',' || c==':') && ++separators>1024)return false;
    return true;
}
// Keep only a small valid document as the baseline for single-line edits.
// Invalid/incomplete JSON can change token boundaries beyond the edited line.
RequestBody gStyledJson;
int editedJsonLine(const string& previous,const string& current) {
    if(previous.empty() || previous==current)return -1;
    const auto first=std::mismatch(previous.begin(),previous.end(),current.begin(),current.end());
    const auto pos=static_cast<size_t>(first.first-previous.begin());
    const auto oldEnd=previous.find('\n',pos),newEnd=current.find('\n',pos);
    if((oldEnd==string::npos)!=(newEnd==string::npos))return -1;
    if(oldEnd!=string::npos && previous.compare(oldEnd,string::npos,current,newEnd,string::npos)!=0)return -1;
    return static_cast<int>(std::count(current.begin(),first.second,'\n'));
}
void updateBodyAppearance() {
    KillTimer(gWindow, BODY_STYLE_TIMER);
    if (!gRichEditModule || gStylingBody || gBodyImeComposing) return;
    auto tab = selectedTab();
    if (!tab || gBodyOwner.lock() != tab) return;
    syncBodyDraft(*tab);
    const auto& request = tab->caseSnapshot ? *tab->caseSnapshot : *tab->request;
    // Synchronize even when styling is skipped. Clear inherited token colors
    // once when a small document grows past the interactive styling limit.
    static bool styled=false;
    const auto& body=request.body.text();
    const bool large=body.size()>STYLE_LIMIT;
    if(large && !styled){gStyledJson.clear();return;}
    gStylingBody = true;
    styled=!large && request.bodyType=="JSON" && highlightJson(body);
    const bool valid=styled && body.find('\n')!=string::npos && isValidJson(body);
    const int line=valid ? editedJsonLine(gStyledJson.text(),body) : -1;
    codeEditor::restyleEditable(gBody,styled,COLOR_PRIMARY,line);
    if(valid)gStyledJson=request.body;
    else gStyledJson.clear();
    gStylingBody = false;
}
LRESULT CALLBACK bodyEditorProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR) {
    if(message==WM_IME_STARTCOMPOSITION){gBodyImeComposing=true;KillTimer(gWindow,BODY_STYLE_TIMER);}
    if(message==WM_IME_ENDCOMPOSITION){
        LRESULT result=DefSubclassProc(h,message,w,l);gBodyImeComposing=false;
        if (auto tab = selectedTab(); tab && tab->bodyPending) scheduleSave();
        SetTimer(gWindow,BODY_STYLE_TIMER,160,nullptr);return result;
    }
    if(gRichEditModule&&message==WM_SETTEXT){
        gStyledJson.clear();
        return codeEditor::loadPlainText(h, l ? reinterpret_cast<const wchar_t*>(l) : L"");
    }
    if(gRichEditModule&&message==WM_PASTE)return SendMessageW(h,EM_PASTESPECIAL,CF_UNICODETEXT,0);
    if(message==WM_KEYDOWN&&GetKeyState(VK_CONTROL)<0&&w=='A'){SendMessageW(h,EM_SETSEL,0,-1);return 0;}
    if(message==WM_NCDESTROY){KillTimer(gWindow,BODY_STYLE_TIMER);RemoveWindowSubclass(h,bodyEditorProc,id);}
    return DefSubclassProc(h,message,w,l);
}
void clearRenderedResponse() {
    cancelPendingFind();
    gResponseView={};
    dropCachedView();
}
// Never divide a CRLF or a UTF-16 surrogate pair between native insertions.
size_t responseChunkEnd(const wstring& text,size_t start) {
    size_t end=std::min(text.size(),start+RESPONSE_CHUNK);
    if(end<text.size() && ((text[end-1]==L'\r' && text[end]==L'\n') ||
        (text[end-1]>=0xd800 && text[end-1]<=0xdbff)))++end;
    return end;
}
void appendResponseChunk(bool finish=false) {
    auto& view=gResponseView;
    if(view.pendingText.empty())return;
    // Native notifications during insertion must not start a second append.
    wstring text;
    text.swap(view.pendingText);
    const size_t end=finish ? text.size() : responseChunkEnd(text,view.rendered);
    const auto chunk=std::wstring_view(text).substr(view.rendered,end-view.rendered);
    if(!codeEditor::appendResponseText(gResponseBody,chunk)){
        // Older Rich Edit implementations may not provide a TOM range.
        DWORD from=0,to=0;
        POINT scroll{};
        SendMessageW(gResponseBody,EM_GETSEL,(WPARAM)&from,(LPARAM)&to);
        SendMessageW(gResponseBody,EM_GETSCROLLPOS,0,(LPARAM)&scroll);
        setText(gResponseBody,text);
        SendMessageW(gResponseBody,EM_SETSEL,from,to);
        SendMessageW(gResponseBody,EM_SETSCROLLPOS,0,(LPARAM)&scroll);
    }else if(end<text.size()){
        view.pendingText=std::move(text);
        view.rendered=end;
        return;
    }
    view.rendered=0;
}
void displayResponse(wstring value,bool pretty,bool progressive=false) {
    // Win32 text controls stop at NUL. Keep its position visible without
    // changing the original bytes used by the response and saved cases.
    const auto nul=value.find(L'\0');
    if(nul!=wstring::npos)std::replace(value.begin()+nul,value.end(),L'\0',L'\u2400');
    gResponseView.plain=!gRichEditModule || value.size()>STYLE_LIMIT;
    SendMessageW(gResponseBody,WM_SETREDRAW,FALSE,0);
    // CRCRLF has special native replacement semantics.
    if(gRichEditModule && progressive && value.size()>2*RESPONSE_CHUNK &&
       value.size()<=RESPONSE_EDIT_LIMIT && value.find(L"\r\r\n")==wstring::npos){
        const auto end=responseChunkEnd(value,0);
        const wchar_t next=value[end];
        value[end]=L'\0';
        setText(gResponseBody,value);
        value[end]=next;
        gResponseView.rendered=end;
        gResponseView.pendingText=std::move(value);
    }else setText(gResponseBody,value);
    // Rich Edit reflows the document for each formatted range. Keep the full
    // text and indentation, but avoid formatting passes on large responses.
    if (!gResponseView.plain) {
        const bool highlight = pretty && highlightJson(value);
        codeEditor::style(gResponseBody, highlight, COLOR_PRIMARY);
    }
    if(gRichEditModule){
        SendMessageW(gResponseBody,EM_SETSEL,0,0);SendMessageW(gResponseBody,EM_EMPTYUNDOBUFFER,0,0);
    }
    updateCodeEditorInsets(gResponseBody);SendMessageW(gResponseBody,WM_SETREDRAW,TRUE,0);InvalidateRect(gResponseBody,nullptr,TRUE);
}
void updateResponseSummary() {
    auto tab=selectedTab();wstring details;
    if(tab){
        const wstring& summary=tab->summary;auto end=summary.rfind(L" ms");
        if(tab->sending)details=summary;
        else if(end!=wstring::npos){
            details=summary.substr(0,end+3);
            if(summary.find(TRUNCATED_SUMMARY,end)!=wstring::npos)details+=TRUNCATED_SUMMARY;
        }
        if(tab->oldResponse)details+=L" · 正在显示上次响应";
    }
    setText(gSummary,details);setVisible(gSummary,(tab&&tab->sending)||!responseToolbarText(details).empty());
    TOOLINFOW tip{sizeof(tip)};tip.uFlags=TTF_IDISHWND|TTF_SUBCLASS;tip.hwnd=gWindow;tip.uId=(UINT_PTR)gSummary;
    tip.lpszText=(LPWSTR)details.c_str();SendMessageW(gSaveTooltip,TTM_UPDATETIPTEXTW,0,(LPARAM)&tip);
    InvalidateRect(gSummary,nullptr,FALSE);
}
void showResponsePage(const ResponseRead* completed=nullptr) {
    auto tab=selectedTab();if(!tab)return;
    cancelPendingFind();
    // Only two modes of the same active response can share the larger
    // cache budget. A hidden, unfinished document has no idle work to do.
    if(gCachedEditor && (gCachedView.owner.lock()==tab ? !gCachedView.source.sameSnapshot(tab->responseBody)
                                                       : !gCachedView.fitsTabCache()))dropCachedView();
    if(gResponsePage!=0 && !gResponseView.pendingText.empty() && !gResponseView.matches(tab))gResponseView={};
    // Switching between raw and formatted representations uses the same bytes.
    auto body=tab->responseBody;
    if(const auto* cached=cachedResponse(body))body=*cached;
    // Keep at most one previous large editor, including its search index.
    // Headers never need to evict the currently rendered document.
    if(gResponsePage==0 && !gResponseView.matches(tab)){
        const auto previous=gResponseView.owner.lock();
        const bool switchingMode=previous==tab && gResponseView.source.sameSnapshot(tab->responseBody);
        const bool cacheable=previous && gResponseView.pendingText.empty() &&
            std::find(gTabs.begin(),gTabs.end(),previous)!=gTabs.end() &&
            gResponseView.bytes()>STYLE_LIMIT &&
            (switchingMode ? gResponseView.bytes()<=4*1024*1024 : previous!=tab && gResponseView.fitsTabCache());
        if(cacheable && !gCachedEditor)gCachedEditor=createResponseEditor(IDC_CACHED_RESPONSE);
        if(gCachedEditor && (cacheable || gCachedView.matches(tab))){
            if(switchingMode && gResponseFindVisible){
                // Both modes share a query, but their match offsets differ.
                gResponseSearch.search(gResponseBody,gRichEditModule!=nullptr,{});
                if(gRichEditModule)gResponseSearch.paint(gResponseBody,0,wstring::npos);
            }
            setVisible(gResponseBody,false);
            std::swap(gResponseBody,gCachedEditor);
            std::swap(gResponseView,gCachedView);
            SetWindowLongPtrW(gResponseBody,GWLP_ID,IDC_RESPONSE_BODY);
            SetWindowLongPtrW(gCachedEditor,GWLP_ID,IDC_CACHED_RESPONSE);
            if(!cacheable)dropCachedView();
        }
        if(!gResponseView.matches(tab))gResponseView={};
    }
    const bool reuse=gResponseView.matches(tab);
    setVisible(gResponseBody,gResponsePage==0);setVisible(gResponseHeaders,gResponsePage==1);
    setVisible(gResponseMode,gResponsePage==0);setVisible(gResponseModeDivider,gResponsePage==0);setVisible(gResponseFind,gResponsePage==0&&!gResponseFindVisible);
    bool showFind=gResponsePage==0&&gResponseFindVisible;
    setVisible(gResponseFindPanel,showFind);setVisible(gFindStatus,showFind);
    if(gResponsePage==0){
        if(!reuse){
            // Only the selected view needs a read. While one is running, a
            // switch simply changes what finishResponseRead will look at next.
            if (completed) body=completed->body;
            if (!body.pending()) {
                const bool fromStart=!tab->selectionStart && !tab->selectionEnd &&
                    !tab->responseScroll.x && !tab->responseScroll.y &&
                    (!gResponseFindVisible || gResponseFindQuery.empty());
                gResponseView.noticeShown=ResponseView::needsNotice(*tab,body);
                const auto& text=tab->rawView ? body.raw() : body.formatted();
                const auto notice=gResponseView.noticeShown ? toWide(ResponseTruncationNotice) : wstring{};
                displayResponse(toWide(text,notice), !tab->rawView,fromStart);
                gResponseView.owner=tab;
                gResponseView.source=tab->responseBody;
                gResponseView.body=std::move(body);
                gResponseView.raw=tab->rawView;
            } else if (!completed && (gResponseRead.running() ||
                       gResponseRead.start([](ResponseRead& read){read.body.load();}, {tab,std::move(body)}))) {
                displayResponse(L"正在读取响应…",false);
            } else {
                // No cache entry on failure. Returning to the page retries.
                displayResponse(L"无法读取此版本的响应。请重试，或重新打开工作区核对用例。",false);
            }
        }
        setText(gResponseMode,tab->rawView?L"原始":L"格式化");
        TOOLINFOW modeTip{sizeof(modeTip)};modeTip.uFlags=TTF_IDISHWND|TTF_SUBCLASS;modeTip.hwnd=gWindow;modeTip.uId=(UINT_PTR)gResponseMode;
        modeTip.lpszText=(LPWSTR)(tab->rawView?L"响应显示方式：原始（点击切换）":L"响应显示方式：格式化（点击切换）");
        SendMessageW(gSaveTooltip,TTM_UPDATETIPTEXTW,0,(LPARAM)&modeTip);
        SendMessageW(gResponseBody,EM_SETSEL,tab->selectionStart,tab->selectionEnd);
        if(gRichEditModule)SendMessageW(gResponseBody,EM_SETSCROLLPOS,0,(LPARAM)&tab->responseScroll);
        else {
            const auto current=SendMessageW(gResponseBody,EM_GETFIRSTVISIBLELINE,0,0);
            SendMessageW(gResponseBody,EM_LINESCROLL,0,tab->firstVisibleLine-current);
            SendMessageW(gResponseBody,WM_HSCROLL,MAKEWPARAM(SB_THUMBPOSITION,tab->horizontalScroll),0);
        }
    } else {
        fillEntryList(gResponseHeaders,tab->responseHeaders,false);
    }
    bool hasResponse=!tab->responseSummary.empty();
    EnableWindow(gResponseMode,hasResponse);
    updateResponseSummary();
    RECT client{};GetClientRect(gWindow,&client);layout((int)client.right,(int)client.bottom);
    if(gResponsePage==0){
        refreshResponseFind(false);
        if(gRichEditModule)SendMessageW(gResponseBody,EM_HIDESELECTION,gResponseFindVisible&&GetFocus()!=gResponseBody,0);
    }
}
void finishResponseRead() {
    auto read=gResponseRead.take();
    const auto tab=selectedTab();
    if (!tab || gResponsePage!=0 || !tab->responseBody.pending() || gResponseView.matches(tab)) return;
    // The original request may have been closed, overwritten, or replaced by
    // a new HTTP result. An unrelated read never paints even an error here.
    if (read.owner.lock()==tab && read.body.sameSnapshot(tab->responseBody))
        showResponsePage(&read);
    else
        showResponsePage();
}
void loadEditor() {
    captureView();gLoadingEditor=true;auto tab=selectedTab();bool active=tab!=nullptr;
    // An explicit reload can also replace the same request after an import.
    KillTimer(gWindow, BODY_STYLE_TIMER);
    gBodyOwner.reset();
    gBodyShowsNuls=false;
    setVisible(gBody,false);
    if (!active) setText(gBody,L"");
    for(HWND control:{gRequestTabs,gMethod,gUrlFrame,gUrlHost,gUrl,gSend,gCancel,gEditorTabs,gSummary,gResponseTabs})EnableWindow(control,active);
    setVisible(gEmptyTitle,!active);setVisible(gEmptyHelp,!active);setVisible(gEmptyNewRequest,!active);
    for(HWND control:{gMethod,gUrlFrame,gUrlHost,gUrl,gEditorTabs,gKvList,gBodyType,gFormat,gCompress,gValidation,gSummary,gResponseTabs,gResponseBody,gResponseHeaders,gBodyNone,gResponseMode,gResponseModeDivider,gResponseFind})setVisible(control,active);
    if (textOf(gSave) == L"已保存") {
        KillTimer(gWindow, SAVE_FEEDBACK_TIMER);
        setText(gSave, L"保存");
    }
    EnableWindow(gUrlHost,active&&gEnvironmentsReady);
    if(!active){clearRenderedResponse();gDisplayedTab.reset();setVisible(gResponseFindPanel,false);setVisible(gFindStatus,false);setVisible(gSend,false);setVisible(gCancel,false);setText(gUrl,L"");setText(gResponseBody,L"");gLoadingEditor=false;return;}
    gEditorPage=tab->editorPage;gResponsePage=tab->responsePage;gResponseFindVisible=tab->findVisible;gResponseFindQuery=tab->findQuery;gResponseFindPosition=tab->findPosition;
    TabCtrl_SetCurSel(gEditorTabs,gEditorPage);TabCtrl_SetCurSel(gResponseTabs,gResponsePage);setText(gResponseFindEdit,tab->findQuery);setText(gFindStatus,tab->findStatus);
    tab->bodyPending=false;
    auto& r=tab->caseSnapshot?*tab->caseSnapshot:*tab->request;normalizeStoredUrlQuery(r);
    selectComboText(gMethod,toWide(r.method));showEffectiveRequestUrl(r);
    int type=0;const char* types[]={"None","JSON","Form URL Encoded","Multipart Form Data","Raw"};for(int i=0;i<5;++i)if(r.bodyType==types[i])type=i;SendMessageW(gBodyType,CB_SETCURSEL,type,0);
    updateResponseSummary();refreshValidation(*tab);setVisible(gSend,!tab->sending);setVisible(gCancel,tab->sending);
    showEditorPage();showResponsePage();gDisplayedTab=tab;gLoadingEditor=false;
    setText(gCancel,tab->cancel?L"正在取消":L"取消");EnableWindow(gCancel,!tab->cancel);
}
// Callers have already captured the previous view. Removing an earlier tab can
// change the selected index without changing the editor or its undo history.
void refreshTabSelection(bool syncTree = true) {
    const auto tab = selectedTab();
    refreshRequestTabs();
    if (!tab || tab != gDisplayedTab.lock()) {
        gDisplayedTab.reset();
        for (int& row : gSelectedEntryRows) row = -1;
        loadEditor();
    }
    if (syncTree) selectTreeTab(tab);
}
void openRequest(ApiRequest* request,ApiRequestCase* requestCase=nullptr,bool syncTree) {
    commitCellEditor();saveEditor();captureView();
    for (size_t i = 0; i < gTabs.size(); ++i) {
        if (gTabs[i]->request != request || gTabs[i]->requestCase != requestCase) continue;
        gSelectedTab = (int)i;
        refreshTabSelection(syncTree);
        return;
    }
    auto tab=std::make_shared<TabState>();tab->request=request;tab->requestCase=requestCase;
    if(requestCase){
        tab->caseSnapshot=std::make_unique<ApiRequest>();
        tab->caseSnapshot->id=request->id;
        RequestContent::copyFields(*requestCase,*tab->caseSnapshot);
        tab->responseBody = requestCase->responseBody;
        tab->responseHeaders = requestCase->responseHeaders;
        tab->summary = toWide(requestCase->responseSummary);
        tab->responseSummary = tab->summary;
        tab->statusCode = (unsigned)wcstoul(tab->summary.c_str(), nullptr, 10);
    }
    gTabs.push_back(tab);gSelectedTab=(int)gTabs.size()-1;gSelectedFolder=findFolderForRequest(request);
    refreshTabSelection(syncTree);
}
// Delete operations already have their own explicit confirmation.
void removeTabAt(int index) {
    auto tab=gTabs[(size_t)index];retireTab(tab);
    gSelectedTab=tabSelectionAfterClose(gSelectedTab,index,(int)gTabs.size());gTabs.erase(gTabs.begin()+index);
}
void refreshAfterTabClose(const std::shared_ptr<TabState>& previous) {
    refreshTabSelection(false);
    if (auto tab = selectedTab(); tab != previous) selectTreeTab(tab, TreeScroll::KeepPosition);
}
void closeTab(int index,bool confirm) {
    if(index<0||index>=(int)gTabs.size())return;
    if(confirm){closeTabRange(index,0);return;}
    commitCellEditor();saveEditor();captureView();
    auto previous=selectedTab();
    removeTabAt(index);
    refreshAfterTabClose(previous);
}
void closeTabRange(int contextIndex,int command) {
    finishSave();
    if(contextIndex<0||contextIndex>=(int)gTabs.size())return;
    commitCellEditor();saveEditor();captureView();
    auto previous=selectedTab();std::vector<std::shared_ptr<TabState>> targets;
    for(int i=0;i<(int)gTabs.size();++i){
        bool target=command==0?i==contextIndex:command==IDM_TAB_CLOSE_ALL?true:
            command==IDM_TAB_CLOSE_OTHERS?i!=contextIndex:command==IDM_TAB_CLOSE_LEFT?i<contextIndex:i>contextIndex;
        if(target)targets.push_back(gTabs[(size_t)i]);
    }
    size_t dirty=0;for(const auto& tab:targets)if(tabDirty(*tab))++dirty;
    int choice=IDNO;
    if(dirty){
        choice=askSaveChanges(L"关闭前处理未保存修改",std::to_wstring(dirty)+L" 个目标标签有未保存修改。保存会提交这些标签及目录结构变更，其他标签的草稿会保留。\n放弃会移除未保存的新建接口及其用例。");
        if(choice==IDCANCEL)return;
        if (choice == IDYES) {
            SaveSelection selection;
            for (const auto& tab : targets) includeTab(selection, *tab);
            if (!saveSelection(std::move(selection), false)) return;
        }
    }
    std::unordered_set<ApiRequest*> removeRequests;
    std::vector<std::unique_ptr<ApiRequest>> removedRequests;
    RemovedCases removed;
    if(choice==IDNO){
        // Only discarding a new parent requires closing the other case tabs.
        // Saving the parent must leave their in-progress edits alone.
        const auto initial = targets;
        for (const auto& target : initial) {
            if (target->requestCase || gSavedContent.requests.count(target->request->id)) continue;
            for (const auto& tab : gTabs)
                if (tab->request == target->request && std::find(targets.begin(), targets.end(), tab) == targets.end())
                    targets.push_back(tab);
        }
        for(const auto& tab:targets){
            if(tab->requestCase){
                auto found=gSavedContent.cases.find(tab->requestCase->id);
                if(found!=gSavedContent.cases.end()){
                    if(tabDirty(*tab))gSidebar.markEdited(tab->requestCase);
                    found->second.apply(*tab->requestCase);
                }else detachCase(*tab->request,tab->requestCase,removed);
            }else{
                auto found=gSavedContent.requests.find(tab->request->id);
                if(found!=gSavedContent.requests.end()){
                    if(tabDirty(*tab))gSidebar.markEdited(tab->request);
                    found->second.apply(*tab->request);
                }
                else removeRequests.insert(tab->request);
            }
        }
    }
    for(const auto& tab:targets)retireTab(tab);
    // Do not reload the discarded editor: its text must never overwrite the restored baseline.
    gTabs.erase(std::remove_if(gTabs.begin(),gTabs.end(),[&](const auto& tab){return std::find(targets.begin(),targets.end(),tab)!=targets.end();}),gTabs.end());
    for(auto request:removeRequests)if(auto folder=findFolderForRequest(request)){
        auto& requests=folder->requests;
        auto row=std::find_if(requests.begin(),requests.end(),[&](const auto& r){return r.get()==request;});
        gSidebar.removeBranch(request);
        gExpandedRequests.erase(request->id);
        removedRequests.push_back(std::move(*row));
        requests.erase(row);
    }
    auto found=std::find(gTabs.begin(),gTabs.end(),previous);
    gSelectedTab=found!=gTabs.end()?(int)std::distance(gTabs.begin(),found):gTabs.empty()?-1:std::min(contextIndex,(int)gTabs.size()-1);
    // Closing tabs alone leaves the catalog intact. Only discarded edits need a tree refresh.
    if(gSidebar.hasEdits())refreshSidebar();
    refreshAfterTabClose(previous);updateDirtyStatus();
}

ApiFolder* createFolder(ApiFolder* parent, const wstring& name) {
    auto folder=std::make_unique<ApiFolder>();
    folder->id=newId();
    folder->name=toUtf8(name);
    auto* created=folder.get();
    (parent ? parent->children : gData.folders).push_back(std::move(folder));
    gSelectedFolder=created;
    gSidebar.insertFolder(parent,*created);
    refreshSidebar(false,{NodeRef::Kind::Folder,created});
    setSaveStatus(L"未保存");
    return created;
}
void addFolder(ApiFolder* parent) {
    wstring name;if(!prompt(parent?L"新增子目录":L"新增目录",L"请输入目录名称：",L"新目录",name))return;
    createFolder(parent,name);
}
void showInsertedRequest(ApiFolder& folder, ApiRequest& request, ApiRequest* before=nullptr) {
    gSidebar.insertRequest(folder,request,before);
    openRequest(&request,nullptr,false);
    refreshSidebar(false,{NodeRef::Kind::Request,&request});
    setSaveStatus(L"未保存");
}
ApiRequest* createRequest(ApiFolder* folder, const wstring& name) {
    if(!folder)folder=gData.folders.empty()?createFolder(nullptr,L"默认目录"):gData.folders.front().get();
    auto request=std::make_unique<ApiRequest>();
    request->id=newId();
    request->name=toUtf8(name);
    auto* created=request.get();
    folder->requests.push_back(std::move(request));
    showInsertedRequest(*folder,*created);
    SetFocus(gUrl);
    return created;
}
void addRequest(ApiFolder* folder) {
    wstring name;if(!prompt(L"新增接口",L"请输入接口名称：",L"新接口",name))return;
    createRequest(folder,name);
}
void showCreateMenu() {
    HMENU menu=CreatePopupMenu();
    AppendMenuW(menu,MF_STRING,IDM_FOLDER_ADD_REQUEST,L"新建接口");
    AppendMenuW(menu,MF_STRING,IDM_FOLDER_ADD_CHILD,L"新建目录");
    RECT bounds{};GetWindowRect(gAddFolder,&bounds);
    int choice=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTALIGN,bounds.right,bounds.bottom,0,gWindow,nullptr);
    DestroyMenu(menu);
    if(choice==IDM_FOLDER_ADD_REQUEST)addRequest(gSelectedFolder);
    else if(choice==IDM_FOLDER_ADD_CHILD)addFolder(nullptr);
}
bool promptRename(string& name, const wchar_t* title, const wchar_t* message) {
    wstring result;
    if (!prompt(title, message, toWide(name), result)) return false;
    auto updated = toUtf8(result);
    if (updated == name) return false;
    name = std::move(updated);
    return true;
}
void renameSelection() {
    if (!gTreeSelection) return;
    const auto kind = gTreeSelection->kind;
    void* target = gTreeSelection->value;
    if (kind == NodeRef::Kind::Folder) {
        auto* folder = static_cast<ApiFolder*>(target);
        if (!promptRename(folder->name, L"重命名目录", L"请输入新的目录名称：")) return;
        gSelectedFolder = folder;
    } else if (kind == NodeRef::Kind::Request) {
        auto* request = static_cast<ApiRequest*>(target);
        if (!promptRename(request->name, L"重命名接口", L"请输入新的接口名称：")) return;
    } else {
        auto* item = static_cast<ApiRequestCase*>(target);
        if (!promptRename(item->name, L"重命名用例", L"请输入新的用例名称：")) return;
        for (auto& tab : gTabs)
            if (tab->requestCase == item) tab->caseSnapshot->name = item->name;
    }
    // The existing row keeps its selection. Reselecting it would scroll back
    // to an offscreen item after the sidebar restored the user's viewport.
    refreshRenamedNode(target);
    if (kind != NodeRef::Kind::Folder) refreshRequestTabs();
    if (kind == NodeRef::Kind::Case) updateDirtyStatus();
    else setSaveStatus(L"未保存");
}
// Capture the displayed editor once. A branch may own several open tabs,
// and loading an intermediate selection would also scroll the sidebar.
template<class Matches>
void closeDeletedTabs(Matches matches) {
    bool changed=false;
    for(int i=(int)gTabs.size()-1;i>=0;--i){
        if(!matches(*gTabs[(size_t)i]))continue;
        if(!changed){commitCellEditor();saveEditor();captureView();changed=true;}
        removeTabAt(i);
    }
    if(changed)refreshTabSelection(false);
}

void deleteConfirmedRequest(ApiRequest* request) {
    auto* folder=findFolderForRequest(request);
    if(!folder)return;
    auto& requests=folder->requests;
    auto pos=std::find_if(requests.begin(),requests.end(),[request](const auto& r){return r.get()==request;});
    closeDeletedTabs([request](const TabState& tab){return tab.request==request;});
    gExpandedRequests.erase(request->id);
    gSidebar.removeBranch(request);
    auto removed=std::move(*pos);
    auto next=requests.erase(pos);
    if(gTabs.empty()&&!requests.empty()){
        if(next==requests.end())--next;
        openRequest(next->get(),nullptr,false);
    }
    refreshSidebar();
    setSaveStatus(L"未保存");
}
void deleteRequest(ApiRequest* request) {
    if(MessageBoxW(gWindow,(L"确定删除接口“"+toWide(request->name)+L"”吗？").c_str(),L"删除接口",MB_YESNO|MB_ICONWARNING)!=IDYES)return;
    deleteConfirmedRequest(request);
}
void deleteConfirmedCase(ApiRequest* request, ApiRequestCase* requestCase) {
    closeDeletedTabs([requestCase](const TabState& tab){return tab.requestCase==requestCase;});
    RemovedCases removed;
    detachCase(*request, requestCase, removed);
    refreshSidebar();
    setSaveStatus(L"未保存");
}
void deleteCase(ApiRequest* request,ApiRequestCase* requestCase) {
    if(!request||!requestCase)return;
    if(MessageBoxW(gWindow,(L"确定删除用例“"+toWide(requestCase->name)+L"”吗？").c_str(),L"删除用例",MB_YESNO|MB_ICONWARNING)!=IDYES)return;
    deleteConfirmedCase(request,requestCase);
}
void deleteConfirmedFolder(ApiFolder* folder) {
    ApiFolder* parent=nullptr;
    auto detach=[&](const auto& self,auto& siblings,ApiFolder* owner)->std::unique_ptr<ApiFolder>{
        for(auto it=siblings.begin();it!=siblings.end();++it){
            if(it->get()==folder){
                parent=owner;
                auto removed=std::move(*it);
                siblings.erase(it);
                return removed;
            }
            if(auto removed=self(self,(*it)->children,it->get()))return removed;
        }
        return {};
    };
    auto removed=detach(detach,gData.folders,nullptr);
    if(!removed)return;
    std::unordered_set<ApiRequest*> requests;
    auto collect=[&](const auto& self,ApiFolder& branch)->void{
        if(gSelectedFolder==&branch)gSelectedFolder=parent;
        for(auto& request:branch.requests){
            requests.insert(request.get());
            gExpandedRequests.erase(request->id);
        }
        for(auto& child:branch.children)self(self,*child);
    };
    collect(collect,*removed);
    closeDeletedTabs([&](const TabState& tab){return requests.count(tab.request)!=0;});
    gSidebar.removeBranch(folder);
    if(gData.folders.empty())createFolder(nullptr,L"默认目录");
    else {
        if(!gSelectedFolder)gSelectedFolder=gData.folders.front().get();
        refreshSidebar();
    }
    setSaveStatus(L"未保存");
}
void deleteFolder(ApiFolder* folder) {
    size_t requestCount=0;std::function<void(ApiFolder&)> count=[&](ApiFolder& item){requestCount+=item.requests.size();for(auto& child:item.children)count(*child);};count(*folder);
    wstring message=requestCount?L"目录“"+toWide(folder->name)+L"”及其子目录中包含 "+std::to_wstring(requestCount)+L" 个接口，删除后接口也会一并删除。是否继续？":L"确定删除目录“"+toWide(folder->name)+L"”吗？";
    if(MessageBoxW(gWindow,message.c_str(),L"删除目录",MB_YESNO|MB_ICONWARNING)!=IDYES)return;
    deleteConfirmedFolder(folder);
}
void duplicateRequest(ApiRequest* request) {
    // A background save may be replacing this request's response readers.
    // Other saves can continue while we duplicate the current snapshots.
    if(gPendingSave && !request->cases.empty()){
        const auto savingCases=[&](const auto& job){
            const auto& saving=job->selection;
            return !job->plan.candidates.empty() && (saving.all || saving.requests.count(request->id) ||
                std::any_of(request->cases.begin(),request->cases.end(),
                    [&](const auto& item){return saving.cases.count(item->id)!=0;}));
        };
        if(savingCases(gPendingSave) || std::any_of(gQueuedSaves.begin(),gQueuedSaves.end(),savingCases))
            finishSave();
    }
    // The tree context menu can duplicate the active request directly.
    if (auto tab = selectedTab(); tab && tab->request == request && !tab->requestCase)
        syncBodyDraft(*tab, !gRichEditModule);
    auto folder=findFolderForRequest(request);if(!folder)return;auto copy=cloneRequest(*request);
    ApiRequest* pointer=copy.get();auto position=std::find_if(folder->requests.begin(),folder->requests.end(),[&](const auto& item){return item.get()==request;});
    if(position!=folder->requests.end())++position;
    auto* before=position==folder->requests.end()?nullptr:position->get();
    folder->requests.insert(position,std::move(copy));
    showInsertedRequest(*folder,*pointer,before);
}
void duplicateSelectedTab() {
    commitCellEditor();saveEditor();auto tab=selectedTab();if(!tab)return;
    if(!tab->caseSnapshot){duplicateRequest(tab->request);return;}
    auto folder=findFolderForRequest(tab->request);if(!folder)return;auto copy=cloneRequest(*tab->caseSnapshot);ApiRequest* pointer=copy.get();
    auto* before=folder->requests.front().get();
    folder->requests.insert(folder->requests.begin(),std::move(copy));
    showInsertedRequest(*folder,*pointer,before);
}
bool hasMoveDestination(const AppData& data) {
    // A request already has one parent. Any second folder is a valid target.
    return data.folders.size()>1 || (!data.folders.empty() && !data.folders.front()->children.empty());
}

std::vector<FolderChoice> moveDestinations(const AppData& data,const ApiFolder* source) {
    std::vector<FolderChoice> choices;
    const auto collect=[&](const auto& self,ApiFolder& folder,const wstring& parent)->void{
        auto path=parent.empty()?toWide(folder.name):parent+L" / "+toWide(folder.name);
        if(&folder!=source)choices.push_back({&folder,path});
        for(auto& child:folder.children)self(self,*child,path);
    };
    for(auto& root:data.folders)collect(collect,*root,{});
    return choices;
}
void moveRequestDirect(ApiRequest* request,ApiFolder* target) {
    ApiFolder* source=findFolderForRequest(request);if(!source||!target||source==target)return;
    std::unique_ptr<ApiRequest> moving;
    for(auto it=source->requests.begin();it!=source->requests.end();++it)if(it->get()==request){moving=std::move(*it);source->requests.erase(it);break;}
    if(!moving)return;
    gSidebar.removeBranch(request);
    target->requests.push_back(std::move(moving));
    gSelectedFolder=target;
    showInsertedRequest(*target,*request);
}

void moveRequest(ApiRequest* request) {
    auto* source=findFolderForRequest(request);
    if(!source || !hasMoveDestination(gData))return;
    const auto choices=moveDestinations(gData,source);
    ApiFolder* target=nullptr;
    if(pickFolder(choices,target))moveRequestDirect(request,target);
}

void showTreeMenu(POINT point) {
    if(!gTreeSelection)return;HMENU menu=CreatePopupMenu();
    if(gTreeSelection->kind==NodeRef::Kind::Folder){AppendMenuW(menu,MF_STRING,IDM_FOLDER_ADD_REQUEST,L"＋ 新增接口");AppendMenuW(menu,MF_STRING,IDM_FOLDER_ADD_CHILD,L"＋ 新增子目录");AppendMenuW(menu,MF_SEPARATOR,0,nullptr);if(gImporting&&((ApiFolder*)gTreeSelection->value)->id==gImportFolderId)AppendMenuW(menu,gImportCancel?MF_GRAYED:MF_STRING,IDM_CANCEL_IMPORT,L"取消导入");else AppendMenuW(menu,gImporting?MF_GRAYED:MF_STRING,IDM_FOLDER_IMPORT,L"导入 OpenAPI/Swagger");AppendMenuW(menu,MF_SEPARATOR,0,nullptr);AppendMenuW(menu,MF_STRING,IDM_FOLDER_RENAME,L"重命名\tF2");AppendMenuW(menu,MF_STRING,IDM_FOLDER_DELETE,L"删除目录\tDelete");}
    else if(gTreeSelection->kind==NodeRef::Kind::Request){
        AppendMenuW(menu,MF_STRING,IDM_REQUEST_OPEN,L"打开接口");
        AppendMenuW(menu,MF_STRING,IDM_REQUEST_RENAME,L"重命名\tF2");
        AppendMenuW(menu,MF_STRING,IDM_REQUEST_DUPLICATE,L"复制接口\tCtrl+D");
        AppendMenuW(menu,hasMoveDestination(gData)?MF_STRING:MF_GRAYED,IDM_REQUEST_MOVE,L"移动接口");
        AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
        AppendMenuW(menu,MF_STRING,IDM_REQUEST_DELETE,L"删除接口\tDelete");
    }
    else {AppendMenuW(menu,MF_STRING,IDM_REQUEST_OPEN,L"打开用例");AppendMenuW(menu,MF_STRING,IDM_REQUEST_RENAME,L"重命名\tF2");AppendMenuW(menu,MF_SEPARATOR,0,nullptr);AppendMenuW(menu,MF_STRING,IDM_CASE_DELETE,L"删除用例\tDelete");}
    // The popup pumps messages. A pending filter may remove its target.
    const auto kind = gTreeSelection->kind;
    const auto value = gTreeSelection->value;
    const auto command = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD, point.x, point.y, 0, gWindow, nullptr);
    DestroyMenu(menu);
    if (command && gTreeSelection && gTreeSelection->kind == kind && gTreeSelection->value == value)
        SendMessageW(gWindow, WM_COMMAND, command, 0);
}
void importOpenApi(ApiFolder* folder) {
    if(!folder||gImporting)return;wstring url;
    if(!prompt(L"导入 OpenAPI/Swagger",L"请输入 Swagger/OpenAPI JSON 地址：",L"https://localhost:7297/swagger/v1/swagger.json",url))return;
    gImporting=true;gImportCancel=false;gImportFolderId=folder->id;InvalidateRect(gTree,nullptr,FALSE);
    RequestSnapshot request;request.method="GET";request.url=toUtf8(url);
    gImportWorker = std::thread([targetId = folder->id, request = std::move(request), window = gWindow]() {
        auto download = std::make_unique<ImportDownload>();
        download->targetId = targetId;
        download->prepare(executeHttp(request, gImportCancel, &gImportRequest, ResponseMode::RawOnly,
                                      HttpTimeouts::fromEnvironment()),
                          request.url, gImportCancel);
        auto* completed = download.release();
        if (!PostMessageW(window, WM_IMPORT_DONE, (WPARAM)completed, 0)) delete completed;
    });
}

void editListCell(int row,int column,bool keyboard=false);
void toggleEntry(int row);
void ensureTrailingEntryRow();
wstring entryCellText(int row,int column) {
    return listCellText(gKvList,row,column);
}
void selectEntryFile(int row) {
    wchar_t path[32768]{};wstring current=entryCellText(row,2);if(current.size()<std::size(path))wcscpy_s(path,current.c_str());
    OPENFILENAMEW dialog{sizeof(dialog)};dialog.hwndOwner=gWindow;dialog.lpstrFile=path;dialog.nMaxFile=(DWORD)std::size(path);dialog.lpstrFilter=L"All files\0*.*\0\0";dialog.nFilterIndex=1;dialog.Flags=OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR|OFN_EXPLORER;
    if(!GetOpenFileNameW(&dialog))return;ListView_SetItemText(gKvList,row,2,path);ensureTrailingEntryRow();saveEditor();scheduleSave();
}
void copySelectedListRow(HWND list,bool enabled) {
    int row=ListView_GetNextItem(list,-1,LVNI_SELECTED);if(row<0)return;wstring text;
    if(enabled)text=ListView_GetCheckState(list,row)?L"True\t":L"False\t";
    int offset=enabled?1:0;text+=listCellText(list,row,offset);text+=L'\t';text+=listCellText(list,row,offset+1);
    if(enabled){for(int column=3;column<=4;++column){text+=L'\t';text+=listCellText(list,row,column);}}
    if(!OpenClipboard(gWindow))return;EmptyClipboard();size_t bytes=(text.size()+1)*sizeof(wchar_t);HGLOBAL memory=GlobalAlloc(GMEM_MOVEABLE,bytes);
    if(memory){void* target=GlobalLock(memory);if(target){memcpy(target,text.c_str(),bytes);GlobalUnlock(memory);if(!SetClipboardData(CF_UNICODETEXT,memory))GlobalFree(memory);}else GlobalFree(memory);}CloseClipboard();
}
void addEntryRow() {
    int index=ListView_GetItemCount(gKvList);LVITEMW item{};item.mask=LVIF_TEXT;item.iItem=index;item.pszText=(LPWSTR)L"";bool previousLoading=gLoadingEntryList;gLoadingEntryList=true;ListView_InsertItem(gKvList,&item);ListView_SetCheckState(gKvList,index,TRUE);gLoadingEntryList=previousLoading;for(int column=1;column<=4;++column)ListView_SetItemText(gKvList,index,column,(LPWSTR)L"");ListView_SetItemState(gKvList,index,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);
}
bool entryRowHasText(int row) {
    for(int column=1;column<=4;++column){if(!entryCellText(row,column).empty())return true;}return false;
}
bool isEntryPlaceholder(int row) {return row==ListView_GetItemCount(gKvList)-1&&!entryRowHasText(row);}
RECT entryCellBounds(int row,int column) {
    RECT bounds{};ListView_GetSubItemRect(gKvList,row,column,LVIR_BOUNDS,&bounds);
    if(column==0){RECT header{};Header_GetItemRect(ListView_GetHeader(gKvList),0,&header);MapWindowPoints(ListView_GetHeader(gKvList),gKvList,(POINT*)&header,2);bounds.left=header.left;bounds.right=header.right;}
    return bounds;
}
LRESULT drawEntryList(NMLVCUSTOMDRAW* draw) {
    if(draw->nmcd.dwDrawStage==CDDS_PREPAINT)return CDRF_NOTIFYITEMDRAW;
    if(draw->nmcd.dwDrawStage!=CDDS_ITEMPREPAINT)return CDRF_DODEFAULT;
    const int row=(int)draw->nmcd.dwItemSpec;HDC dc=draw->nmcd.hdc;int saved=SaveDC(dc);
    // The editor is an overlapping sibling of the list. Protect it even when
    // custom drawing uses a buffer that does not inherit the window DC's clip.
    if(gCellEditor){
        RECT editor{};GetWindowRect(gCellEditor,&editor);MapWindowPoints(nullptr,gKvList,(POINT*)&editor,2);
        ExcludeClipRect(dc,editor.left,editor.top,editor.right,editor.bottom);
    }
    RECT bounds{};ListView_GetItemRect(gKvList,row,&bounds,LVIR_BOUNDS);
    bool placeholder=isEntryPlaceholder(row),checked=ListView_GetCheckState(gKvList,row)!=FALSE;
    bool focused=GetFocus()==gKvList&&row==ListView_GetNextItem(gKvList,-1,LVNI_SELECTED);
    bool editing=gCellEditor&&row==gEditRow,hot=row==gEntryHotRow;
    COLORREF background=focused||editing?COLOR_ENTRY_EDIT:(hot?COLOR_ROW_HOT:COLOR_WHITE);
    ui::drawing::solidRect(dc,bounds,background);SetBkMode(dc,TRANSPARENT);
    for(int column=0;column<6;++column){
        RECT cell=entryCellBounds(row,column);if(!RectVisible(dc,&cell))continue;
        int cellState=SaveDC(dc);IntersectClipRect(dc,cell.left,cell.top,cell.right,cell.bottom);
        int cx=(cell.left+cell.right)/2,cy=(cell.top+cell.bottom)/2;
        if(column==0){
            if(placeholder){
                HPEN pen=CreatePen(PS_SOLID,px(1),COLOR_ACCENT);auto old=SelectObject(dc,pen);
                MoveToEx(dc,cx-px(4),cy,nullptr);LineTo(dc,cx+px(4)+1,cy);MoveToEx(dc,cx,cy-px(4),nullptr);LineTo(dc,cx,cy+px(4)+1);SelectObject(dc,old);DeleteObject(pen);
            }else{
                RECT box{cx-px(7),cy-px(7),cx+px(7),cy+px(7)};
                ui::drawing::roundedRect(dc,box,checked?COLOR_CHECKED_FACE:COLOR_WHITE,
                                         checked?COLOR_CHECKED_EDGE:COLOR_UNCHECKED_EDGE,px(CHECKBOX_DIAMETER));
                if(checked){HPEN pen=CreatePen(PS_SOLID,px(1),COLOR_ACCENT);auto oldPen=SelectObject(dc,pen);MoveToEx(dc,cx-px(4),cy,nullptr);LineTo(dc,cx-px(1),cy+px(3));LineTo(dc,cx+px(4),cy-px(3));SelectObject(dc,oldPen);DeleteObject(pen);}
            }
        }else if(column==5){
            if(!placeholder&&(hot||focused||editing)){
                bool deleteHot=hot&&gEntryHotColumn==5;RECT button{cx-px(11),cy-px(11),cx+px(11),cy+px(11)};
                if(deleteHot)fillRoundRect(dc,button,COLOR_DELETE_HOT,HOVER_DIAMETER);
                HPEN pen=CreatePen(PS_SOLID,px(1),deleteHot?COLOR_DELETE_ICON:COLOR_SECONDARY);auto old=SelectObject(dc,pen);
                MoveToEx(dc,cx-px(3),cy-px(3),nullptr);LineTo(dc,cx+px(3)+1,cy+px(3)+1);MoveToEx(dc,cx+px(3),cy-px(3),nullptr);LineTo(dc,cx-px(3)-1,cy+px(3)+1);SelectObject(dc,old);DeleteObject(pen);
            }
        }else{
            cell.left+=px(CELL_PADDING);cell.right-=px(CELL_PADDING);wstring text=entryCellText(row,column);COLORREF color=checked?COLOR_PRIMARY:COLOR_ROW_DISABLED;
            SelectObject(dc,gUiFont);
            if(placeholder){if(column==1){text=gEditorPage==1?L"添加请求头…":L"添加参数…";color=COLOR_ACCENT;}else text.clear();}
            else if(column==3&&!text.empty()){
                COLORREF tint=COLOR_TYPE_FACE;color=COLOR_TYPE_TEXT;
                if(_wcsicmp(text.c_str(),L"number")==0){tint=COLOR_NUMBER_FACE;color=COLOR_NUMBER_TEXT;}
                else if(_wcsicmp(text.c_str(),L"file")==0){tint=COLOR_FILE_FACE;color=COLOR_FILE_TEXT;}
                if(!checked){tint=COLOR_SIDEBAR;color=COLOR_ROW_DISABLED;}
                SelectObject(dc,gEntryTypeFont);SIZE size{};GetTextExtentPoint32W(dc,text.c_str(),(int)text.size(),&size);
                RECT badge{cell.left,cy-px(10),std::min(cell.right,cell.left+size.cx+px(16)),cy+px(10)};
                if(badge.right>badge.left){fillRoundRect(dc,badge,tint,TYPE_BADGE_DIAMETER);cell=badge;cell.left+=px(8);cell.right-=px(8);}
            }else if(column==4)color=checked?COLOR_SECONDARY:COLOR_ROW_DISABLED;
            else if(column==2&&text.empty()){text=L"—";color=COLOR_EMPTY_VALUE;}
            SetTextColor(dc,color);DrawTextW(dc,text.c_str(),(int)text.size(),&cell,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
        }
        RestoreDC(dc,cellState);
    }
    RECT line{bounds.left+px(CELL_PADDING),bounds.bottom-1,bounds.right-px(CELL_PADDING),bounds.bottom};
    ui::drawing::solidRect(dc,line,COLOR_ROW_SEPARATOR);
    if(editing){RECT cell=entryCellBounds(row,gEditColumn);RECT underline{cell.left+px(CELL_PADDING),cell.bottom-px(3),cell.right-px(CELL_PADDING),cell.bottom-px(2)};FillRect(dc,&underline,gAccentBrush);}
    if(focused){RECT cell=entryCellBounds(row,gFocusedEntryColumn);InflateRect(&cell,-px(3),-px(3));drawFocusRing(dc,cell);}
    RestoreDC(dc,saved);return CDRF_SKIPDEFAULT;
}
void ensureTrailingEntryRow() {
    int count=ListView_GetItemCount(gKvList);while(count>1&&!entryRowHasText(count-1)&&!entryRowHasText(count-2)){ListView_DeleteItem(gKvList,--count);}if(count==0||entryRowHasText(count-1))addEntryRow();
}
void deleteEntryRow(int row=-1){if(row<0)row=ListView_GetNextItem(gKvList,-1,LVNI_SELECTED);if(row>=0){gEntryHotRow=gEntryHotColumn=-1;bool previousLoading=gLoadingEntryList;gLoadingEntryList=true;ListView_DeleteItem(gKvList,row);gLoadingEntryList=previousLoading;ensureTrailingEntryRow();saveEditor();scheduleSave();}}
void commitCellEditor(bool save) {
    if(!gCellEditor)return;HWND editor=gCellEditor;gCellEditor=nullptr;
    if(save&&gEditRow>=0&&gEditColumn>=0){wstring value=textOf(editor);ListView_SetItemText(gKvList,gEditRow,gEditColumn,(LPWSTR)value.c_str());}
    int editedRow=gEditRow;DestroyWindow(editor);gEditRow=gEditColumn=-1;
    if(editedRow>=0)ListView_RedrawItems(gKvList,editedRow,editedRow);
    if(save&&editedRow>=0){if(entryCellText(editedRow,3).empty()&&(!entryCellText(editedRow,1).empty()||!entryCellText(editedRow,2).empty()))ListView_SetItemText(gKvList,editedRow,3,(LPWSTR)L"string");ensureTrailingEntryRow();}
    saveEditor();if(save)scheduleSave();
}
void navigateEntry(bool backwards) {
    int row=gEditRow,column=gEditColumn;
    if(row<0){row=ListView_GetNextItem(gKvList,-1,LVNI_SELECTED);column=gFocusedEntryColumn;}
    if(row<0){moveFocus(gKvList,backwards);return;}
    commitCellEditor();
    EntryCell next=nextEntryCell(row,column,ListView_GetItemCount(gKvList),backwards);
    if(next.row<0){moveFocus(gKvList,backwards);return;}
    editListCell(next.row,next.column,true);
}
void paintEntryTypeEditor(HWND h,HDC dc) {
    int saved=SaveDC(dc);RECT client{};GetClientRect(h,&client);
    COMBOBOXINFO info{sizeof(info)};
    if(GetComboBoxInfo(h,&info)){RECT input{};GetWindowRect(info.hwndItem,&input);MapWindowPoints(nullptr,h,(POINT*)&input,2);ExcludeClipRect(dc,input.left,input.top,input.right,input.bottom);}
    SetDCBrushColor(dc,COLOR_ENTRY_EDIT);FillRect(dc,&client,(HBRUSH)GetStockObject(DC_BRUSH));
    HPEN pen=CreatePen(PS_SOLID,std::max(1,px(1)),COLOR_SECONDARY);auto oldPen=SelectObject(dc,pen);
    int cx=client.right-px(12),cy=(client.top+client.bottom)/2;
    MoveToEx(dc,cx-px(3),cy-px(1),nullptr);LineTo(dc,cx,cy+px(2));LineTo(dc,cx+px(3)+1,cy-px(1)-1);
    SelectObject(dc,oldPen);DeleteObject(pen);RestoreDC(dc,saved);
}
LRESULT CALLBACK cellEditorProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR) {
    bool typeEditor=h==gCellEditor&&gEditColumn==3;
    if(typeEditor){
        if(message==WM_ERASEBKGND)return 1;
        if(message==WM_PAINT){PAINTSTRUCT paint{};HDC dc=BeginPaint(h,&paint);paintEntryTypeEditor(h,dc);EndPaint(h,&paint);return 0;}
        if(message==WM_PRINTCLIENT){if(w)paintEntryTypeEditor(h,(HDC)w);return 0;}
        if(message==WM_PRINT){LRESULT result=DefSubclassProc(h,message,w,l);if(w)paintEntryTypeEditor(h,(HDC)w);return result;}
        if(message==WM_CTLCOLOREDIT)return SendMessageW(gWindow,message,w,l);
    }
    if(message==WM_IME_STARTCOMPOSITION)gImeComposing=true;
    if(message==WM_IME_ENDCOMPOSITION)gImeComposing=false;
    if(message==WM_KEYDOWN&&!gImeComposing){
        if(w==VK_TAB){navigateEntry(GetKeyState(VK_SHIFT)<0);return 0;}
        if(w==VK_RETURN||w==VK_ESCAPE){
            int row=gEditRow;gFocusedEntryColumn=gEditColumn;commitCellEditor(w!=VK_ESCAPE);
            ListView_SetItemState(gKvList,row,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);SetFocus(gKvList);return 0;
        }
    }
    if(message==WM_KILLFOCUS&&gCellEditor&&(HWND)w!=gCellEditor&&!IsChild(gCellEditor,(HWND)w)){commitCellEditor();return 0;}
    LRESULT result=DefSubclassProc(h,message,w,l);
    if(typeEditor&&IsWindow(h)&&(message==WM_SETFOCUS||message==WM_KILLFOCUS||message==CB_SETCURSEL||message==WM_KEYDOWN||message==WM_LBUTTONUP))InvalidateRect(h,nullptr,FALSE);
    return result;
}
LRESULT CALLBACK kvListProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR) {
    if(message==WM_MOUSEMOVE){
        LVHITTESTINFO hit{};hit.pt={(short)LOWORD(l),(short)HIWORD(l)};ListView_SubItemHitTest(h,&hit);
        int previousRow=gEntryHotRow,previousColumn=gEntryHotColumn;gEntryHotRow=hit.iItem;gEntryHotColumn=hit.iSubItem;
        if(previousRow!=gEntryHotRow){
            if(previousRow>=0)ListView_RedrawItems(h,previousRow,previousRow);
            if(gEntryHotRow>=0)ListView_RedrawItems(h,gEntryHotRow,gEntryHotRow);
        }else if(gEntryHotRow>=0&&previousColumn!=gEntryHotColumn&&(previousColumn==5||gEntryHotColumn==5)){
            // Only the delete button changes appearance within the same row.
            RECT action=entryCellBounds(gEntryHotRow,5);InvalidateRect(h,&action,FALSE);
        }
        TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,h,0};TrackMouseEvent(&track);
    }
    if(message==WM_MOUSELEAVE||message==WM_MOUSEWHEEL||message==WM_VSCROLL||message==WM_HSCROLL){
        if(message!=WM_MOUSELEAVE)commitCellEditor();int previous=gEntryHotRow;gEntryHotRow=gEntryHotColumn=-1;if(previous>=0)ListView_RedrawItems(h,previous,previous);
    }
    if(message==WM_NOTIFY){auto header=(NMHDR*)l;if(header->hwndFrom==ListView_GetHeader(h)&&(header->code==HDN_BEGINTRACKW||header->code==HDN_BEGINTRACKA))commitCellEditor();}
    if(message==WM_SETFOCUS||message==WM_KILLFOCUS)InvalidateRect(h,nullptr,FALSE);
    if(message==WM_KEYDOWN) {
        int row=ListView_GetNextItem(h,-1,LVNI_SELECTED);
        if(w==VK_TAB){navigateEntry(GetKeyState(VK_SHIFT)<0);return 0;}
        if(w==VK_LEFT||w==VK_RIGHT){gFocusedEntryColumn=std::clamp(gFocusedEntryColumn+(w==VK_LEFT?-1:1),1,4);InvalidateRect(h,nullptr,FALSE);return 0;}
        if(w==VK_INSERT){int count=ListView_GetItemCount(gKvList);if(count>0)editListCell(count-1,1);return 0;}
        if(w==VK_DELETE){deleteEntryRow();return 0;}
        if(GetKeyState(VK_CONTROL)<0&&w=='C'){copySelectedListRow(h,true);return 0;}
        if((w==VK_RETURN||w==VK_F2)&&row>=0){editListCell(row,gFocusedEntryColumn,true);return 0;}
        if(w==VK_SPACE&&row>=0){if(isEntryPlaceholder(row))editListCell(row,1,true);else toggleEntry(row);return 0;}
    }
    if(message==WM_LBUTTONDOWN) {
        LVHITTESTINFO hit{};hit.pt={(short)LOWORD(l),(short)HIWORD(l)};ListView_SubItemHitTest(h,&hit);
        if(hit.iItem>=0&&hit.iSubItem==0){if(!isEntryPlaceholder(hit.iItem))toggleEntry(hit.iItem);return 0;}
    }
    if(message==WM_LBUTTONUP) {
        // Let the list view finish its native click handling first, then open the
        // cell editor.  Creating it from NM_CLICK can make the list reclaim the
        // focus immediately, so the editor disappears before text can be typed.
        LVHITTESTINFO hit{};hit.pt={(short)LOWORD(l),(short)HIWORD(l)};ListView_SubItemHitTest(h,&hit);if(hit.iItem>=0&&hit.iSubItem==0){if(isEntryPlaceholder(hit.iItem))PostMessageW(gWindow,WM_EDIT_ENTRY_CELL,(WPARAM)hit.iItem,1);return 0;}
        if(hit.iItem>=0&&hit.iSubItem==5){if(!isEntryPlaceholder(hit.iItem))deleteEntryRow(hit.iItem);return 0;}
        LRESULT result=DefSubclassProc(h,message,w,l);
        if(hit.iItem>=0&&hit.iSubItem>=1&&hit.iSubItem<=4)PostMessageW(gWindow,WM_EDIT_ENTRY_CELL,(WPARAM)hit.iItem,(LPARAM)hit.iSubItem);
        return result;
    }
    return DefSubclassProc(h,message,w,l);
}
void paintResponseHeader(HWND header,HDC dc) {
    RECT client{};GetClientRect(header,&client);FillRect(dc,&client,gSidebarBrush);
    int saved=SaveDC(dc);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,COLOR_SECONDARY);SelectObject(dc,gUiFont);
    for(int column=0;column<Header_GetItemCount(header);++column){
        RECT cell{};if(!Header_GetItemRect(header,column,&cell))continue;
        cell.left+=px(CELL_PADDING);cell.right-=px(CELL_PADDING);
        wchar_t label[32]{};HDITEMW item{};item.mask=HDI_TEXT;item.pszText=label;item.cchTextMax=(int)std::size(label);
        if(Header_GetItem(header,column,&item))DrawTextW(dc,label,-1,&cell,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
    }
    RECT line{client.left,client.bottom-1,client.right,client.bottom};FillRect(dc,&line,gBorderBrush);RestoreDC(dc,saved);
}
LRESULT CALLBACK responseHeaderProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR) {
    if(message==HDM_LAYOUT){
        LRESULT result=DefSubclassProc(h,message,w,l);auto info=(HDLAYOUT*)l;
        info->prc->top+=px(ENTRY_HEADER_HEIGHT)-info->pwpos->cy;info->pwpos->cy=px(ENTRY_HEADER_HEIGHT);return result;
    }
    if(message==WM_ERASEBKGND)return 1;
    if(message==WM_PAINT){PAINTSTRUCT paint{};HDC dc=BeginPaint(h,&paint);paintResponseHeader(h,dc);EndPaint(h,&paint);return 0;}
    if(message==WM_PRINTCLIENT){paintResponseHeader(h,(HDC)w);return 0;}
    if(message==WM_NCDESTROY)RemoveWindowSubclass(h,responseHeaderProc,id);
    return DefSubclassProc(h,message,w,l);
}
void updateResponseHeaderMetrics(HWND list) {
    HWND header=ListView_GetHeader(list);if(!header)return;
    DWORD_PTR refData{};bool relayout=false;
    if(!GetWindowSubclass(header,responseHeaderProc,18,&refData)){
        SetWindowSubclass(header,responseHeaderProc,18,0);applyFont(header);relayout=true;
    }
    HIMAGELIST current=ListView_GetImageList(list,LVSIL_SMALL);int width=0,height=0;
    if(!current||!ImageList_GetIconSize(current,&width,&height)||height!=px(ENTRY_ROW_HEIGHT)-1){
        HIMAGELIST spacing=ImageList_Create(1,px(ENTRY_ROW_HEIGHT)-1,ILC_COLOR32,1,1);
        if(spacing){HIMAGELIST old=ListView_SetImageList(list,spacing,LVSIL_SMALL);if(old)ImageList_Destroy(old);relayout=true;}
    }
    if(relayout)SetWindowPos(list,nullptr,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE|SWP_FRAMECHANGED);
}
LRESULT drawResponseHeaders(NMLVCUSTOMDRAW* draw) {
    if(draw->nmcd.dwDrawStage==CDDS_PREPAINT)return CDRF_NOTIFYITEMDRAW;
    if(draw->nmcd.dwDrawStage!=CDDS_ITEMPREPAINT)return CDRF_DODEFAULT;
    HWND list=draw->nmcd.hdr.hwndFrom;int row=(int)draw->nmcd.dwItemSpec;HDC dc=draw->nmcd.hdc;
    RECT bounds{};if(!ListView_GetItemRect(list,row,&bounds,LVIR_BOUNDS))return CDRF_DODEFAULT;
    int saved=SaveDC(dc);bool selected=(ListView_GetItemState(list,row,LVIS_SELECTED)&LVIS_SELECTED)!=0;
    COLORREF background=selected?COLOR_ENTRY_EDIT:((draw->nmcd.uItemState&CDIS_HOT)?COLOR_ROW_HOT:COLOR_WHITE);
    ui::drawing::solidRect(dc,bounds,background);SetBkMode(dc,TRANSPARENT);
    HWND header=ListView_GetHeader(list);
    for(int column=0;column<2;++column){
        RECT cell{};if(!ListView_GetSubItemRect(list,row,column,LVIR_BOUNDS,&cell))continue;
        if(column==0){RECT first{};Header_GetItemRect(header,0,&first);MapWindowPoints(header,list,(POINT*)&first,2);cell.left=first.left;cell.right=first.right;}
        int cellSaved=SaveDC(dc);IntersectClipRect(dc,cell.left,cell.top,cell.right,cell.bottom);
        cell.left+=px(CELL_PADDING);cell.right-=px(CELL_PADDING);wstring value=listCellText(list,row,column);
        if(column==0){SelectObject(dc,gTreeFolderFont);SetTextColor(dc,COLOR_PRIMARY);}
        else {SelectObject(dc,gUiFont);if(value.empty()){value=L"—";SetTextColor(dc,COLOR_EMPTY_VALUE);}else SetTextColor(dc,COLOR_SECONDARY);}
        DrawTextW(dc,value.c_str(),(int)value.size(),&cell,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
        RestoreDC(dc,cellSaved);
    }
    RECT client{};GetClientRect(list,&client);RECT line{client.left+px(CELL_PADDING),bounds.bottom-1,client.right-px(CELL_PADDING),bounds.bottom};
    if(line.right>line.left)ui::drawing::solidRect(dc,line,COLOR_ROW_SEPARATOR);
    if(selected&&GetFocus()==list&&!(SendMessageW(list,WM_QUERYUISTATE,0,0)&UISF_HIDEFOCUS)){
        RECT focus=bounds;InflateRect(&focus,-px(3),-px(3));drawFocusRing(dc,focus);
    }
    RestoreDC(dc,saved);return CDRF_SKIPDEFAULT;
}
LRESULT CALLBACK responseHeadersProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR) {
    if(message==WM_KEYDOWN&&GetKeyState(VK_CONTROL)<0&&w=='C'){copySelectedListRow(h,false);return 0;}
    LRESULT result=DefSubclassProc(h,message,w,l);
    if(message==WM_SIZE)updateResponseHeaderMetrics(h);
    if(message==WM_SETFONT){updateResponseHeaderMetrics(h);applyFont(ListView_GetHeader(h));}
    return result;
}
void layoutResponseFindControls() {
    RECT panel{};GetClientRect(gResponseFindPanel,&panel);int width=dip(panel.right);
    HDC dc=GetDC(gFindStatus);auto oldFont=(HFONT)SelectObject(dc,gUiFont);SIZE statusSize{};wstring status=textOf(gFindStatus);
    GetTextExtentPoint32W(dc,status.c_str(),(int)status.size(),&statusSize);SelectObject(dc,oldFont);ReleaseDC(gFindStatus,dc);
    int statusWidth=std::clamp(dip(statusSize.cx)+12,48,154),editWidth=std::max(1,width-28-statusWidth-88);
    MoveWindow(gResponseFindEdit,px(28),px(6),px(editWidth),px(22),TRUE);
    MoveWindow(gFindStatus,px(28+editWidth),px(2),px(statusWidth),px(28),TRUE);
    MoveWindow(gResponseFindPrev,px(width-88),px(2),px(28),px(28),TRUE);
    MoveWindow(gResponseFindNext,px(width-60),px(2),px(28),px(28),TRUE);
    MoveWindow(gResponseFindClose,px(width-32),px(2),px(28),px(28),TRUE);
}
void updateResponseFindStatus() {
    const auto& matches = gResponseSearch.matches();
    const size_t current = matches.indexOf(gResponseFindPosition);
    const bool found = current != wstring::npos;
    wstring status=gResponseFindQuery.empty()?L"":L"未找到";
    if(found)status=(gResponseFindWrapped?L"↻ ":L"")+std::to_wstring(current+1)+L" / "+std::to_wstring(matches.size());
    setText(gFindStatus,status);EnableWindow(gResponseFindPrev,found);EnableWindow(gResponseFindNext,found);
    layoutResponseFindControls();
    InvalidateRect(gFindStatus,nullptr,TRUE);
}
void paintResponseMatches() {
    if (gRichEditModule && gResponsePage == 0 && !gFindPending)
        gResponseSearch.paint(gResponseBody, gResponseFindQuery.size(), gResponseFindPosition);
}
void selectResponseMatch() {
    // Rich Edit ignores EM_SCROLLCARET while its selection is hidden. Reveal it
    // for scrolling, then restore our match backgrounds without moving focus.
    bool hideSelection=gRichEditModule&&gResponseFindVisible&&GetFocus()!=gResponseBody;
    if(hideSelection)SendMessageW(gResponseBody,EM_HIDESELECTION,FALSE,0);
    size_t end=gResponseFindPosition+gResponseFindQuery.size();
    SendMessageW(gResponseBody,EM_SETSEL,end,end);
    SendMessageW(gResponseBody,EM_SCROLLCARET,0,0);
    // Reveal both ends: scrolling only the caret can leave the start clipped
    // when navigating left. For a match wider than the viewport, show its start.
    SendMessageW(gResponseBody,EM_SETSEL,gResponseFindPosition,gResponseFindPosition);
    SendMessageW(gResponseBody,EM_SCROLLCARET,0,0);
    SendMessageW(gResponseBody,EM_SETSEL,gResponseFindPosition,end);
    if(hideSelection)SendMessageW(gResponseBody,EM_HIDESELECTION,TRUE,0);
}
void refreshResponseFind(bool selectFirst) {
    cancelPendingFind();
    if (!gResponseFindVisible || gResponsePage != 0) return;
    if (gResponseView.owner.expired()) {
        // A placeholder is not response data. Keep the query and saved
        // position intact until the matching revision reaches the editor.
        if (selectFirst) gResponseFindPosition=wstring::npos;
        KillTimer(gWindow,FIND_WRAP_TIMER);
        setText(gFindStatus,gResponseRead.running() && !gResponseFindQuery.empty() ? L"…" : L"");
        EnableWindow(gResponseFindPrev,FALSE);
        EnableWindow(gResponseFindNext,FALSE);
        return;
    }
    gResponseSearch.search(gResponseBody, gRichEditModule != nullptr, gResponseFindQuery);
    const auto& matches = gResponseSearch.matches();
    const bool valid = matches.indexOf(gResponseFindPosition) != wstring::npos;
    if (selectFirst || !valid) {
        gResponseFindPosition = matches.empty() ? wstring::npos : matches.front();
        if (!matches.empty()) selectResponseMatch();
    }
    gResponseFindWrapped=false;KillTimer(gWindow,FIND_WRAP_TIMER);updateResponseFindStatus();paintResponseMatches();
}
void responseQueryChanged(){
    gResponseFindQuery=textOf(gResponseFindEdit);
    if(gResponseFindVisible && gResponsePage==0 && !gResponseFindQuery.empty() &&
       gResponseView.bytes()>=FIND_DELAY_THRESHOLD && SetTimer(gWindow,RESPONSE_FIND_TIMER,120,nullptr)){
        gFindPending=true;
        gResponseFindPosition=wstring::npos;
        KillTimer(gWindow,FIND_WRAP_TIMER);
        setText(gFindStatus,L"…");
        EnableWindow(gResponseFindPrev,TRUE);
        EnableWindow(gResponseFindNext,TRUE);
    }else refreshResponseFind(true);
    captureView();
}
wstring responseRange(LONG start,LONG end){
    if(!gRichEditModule)return responseText().substr(start,end-start);
    wstring value(static_cast<size_t>(end-start)+1,L'\0');
    TEXTRANGEW range{{start,end},value.data()};
    const auto count=SendMessageW(gResponseBody,EM_GETTEXTRANGE,0,(LPARAM)&range);
    value.resize(count>0 ? static_cast<size_t>(count) : 0);
    return value;
}
void showResponseFind(bool visible) {
    cancelPendingFind();
    auto tab=selectedTab();if(!tab)return;
    wstring seed;
    if(visible&&gResponsePage==0&&GetFocus()==gResponseBody&&gResponseView.owner.lock()==tab){
        DWORD start=0,end=0;SendMessageW(gResponseBody,EM_GETSEL,(WPARAM)&start,(LPARAM)&end);
        if(end>start){seed=responseRange(start,end);if(seed.find_first_of(L"\r\n")!=wstring::npos)seed.clear();}
    }
    captureView();gResponseFindVisible=visible;tab->findVisible=visible;
    bool switchedPage=visible&&gResponsePage!=0;
    if(switchedPage){gResponsePage=0;tab->responsePage=0;TabCtrl_SetCurSel(gResponseTabs,0);showResponsePage();}
    if(!seed.empty()){
        bool loading=gLoadingEditor;gLoadingEditor=true;setText(gResponseFindEdit,seed);gLoadingEditor=loading;gResponseFindQuery=seed;
    }
    setVisible(gResponseFind, !visible&&gResponsePage==0);setVisible(gResponseFindPanel,visible);setVisible(gFindStatus,visible);
    RECT client{};GetClientRect(gWindow,&client);layout((int)client.right,(int)client.bottom);
    if(visible){
        if(!switchedPage)refreshResponseFind(!seed.empty());SetFocus(gResponseFindEdit);SendMessageW(gResponseFindEdit,EM_SETSEL,0,-1);
        if(gRichEditModule)SendMessageW(gResponseBody,EM_HIDESELECTION,TRUE,0);
    }else{
        gResponseSearch.search(gResponseBody, gRichEditModule != nullptr, {});
        gResponseFindWrapped=false;KillTimer(gWindow,FIND_WRAP_TIMER);updateResponseFindStatus();paintResponseMatches();
        SetFocus(gResponseBody);if(gRichEditModule)SendMessageW(gResponseBody,EM_HIDESELECTION,FALSE,0);
    }
    captureView();
}
void findInResponseBody(bool forward) {
    if(gFindPending){refreshResponseFind(true);captureView();return;}
    const auto& matches = gResponseSearch.matches();
    if(!selectedTab()||matches.empty())return;
    size_t index = matches.indexOf(gResponseFindPosition);
    if (index == wstring::npos) index = 0;
    gResponseFindWrapped=forward?index+1==matches.size():index==0;
    index=forward?(index+1)%matches.size():(index+matches.size()-1)%matches.size();
    gResponseFindPosition=matches[index];updateResponseFindStatus();
    KillTimer(gWindow,FIND_WRAP_TIMER);if(gResponseFindWrapped)SetTimer(gWindow,FIND_WRAP_TIMER,1500,nullptr);
    selectResponseMatch();paintResponseMatches();captureView();
}
LRESULT CALLBACK responseFindEditProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR) {
    if(message==WM_IME_STARTCOMPOSITION)gImeComposing=true;
    if(message==WM_IME_ENDCOMPOSITION){LRESULT result=DefSubclassProc(h,message,w,l);gImeComposing=false;responseQueryChanged();return result;}
    if(message==WM_SETFOCUS||message==WM_KILLFOCUS)InvalidateRect(gResponseFindPanel,nullptr,FALSE);
    if(message==WM_KEYDOWN&&!gImeComposing&&w==VK_RETURN){findInResponseBody(GetKeyState(VK_SHIFT)>=0);return 0;}
    if(message==WM_KEYDOWN&&!gImeComposing&&w==VK_ESCAPE){showResponseFind(false);return 0;}
    if(message==WM_CHAR&&!gImeComposing&&(w==VK_RETURN||w==VK_ESCAPE))return 0;
    if(message==WM_KEYDOWN&&GetKeyState(VK_CONTROL)<0&&w=='F'){SendMessageW(h,EM_SETSEL,0,-1);return 0;}
    return DefSubclassProc(h,message,w,l);
}
LRESULT CALLBACK responseFindPanelProc(HWND h,UINT message,WPARAM w,LPARAM l) {
    if(message==WM_COMMAND||message==WM_DRAWITEM||message==WM_CTLCOLORSTATIC||message==WM_CTLCOLOREDIT)return SendMessageW(gWindow,message,w,l);
    if(message==WM_ERASEBKGND)return 1;
    if(message==WM_PAINT){
        PAINTSTRUCT paint{};HDC dc=BeginPaint(h,&paint);RECT rect{};GetClientRect(h,&rect);FillRect(dc,&rect,gWhiteBrush);
        ui::drawing::focusRing(dc,rect,fieldBorder(GetFocus()==gResponseFindEdit,false),px(FIELD_DIAMETER),px(1));
        auto oldBrush=SelectObject(dc,GetStockObject(NULL_BRUSH));
        HPEN icon=CreatePen(PS_SOLID,px(1),COLOR_SECONDARY);auto oldPen=(HPEN)SelectObject(dc,icon);
        int x=px(8),y=(rect.bottom-px(10))/2;Ellipse(dc,x,y,x+px(9),y+px(9));MoveToEx(dc,x+px(8),y+px(8),nullptr);LineTo(dc,x+px(13),y+px(13));
        SelectObject(dc,oldPen);SelectObject(dc,oldBrush);DeleteObject(icon);EndPaint(h,&paint);return 0;
    }
    return DefWindowProcW(h,message,w,l);
}
LRESULT CALLBACK responseBodyProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR) {
    if(h!=gResponseBody)return DefSubclassProc(h,message,w,l);
    // A search index, a native Select All or an end-of-document command
    // must see the entire document even when fired before the next idle pass.
    if(!gResponseView.pendingText.empty() &&
       (message==EM_GETTEXTLENGTHEX || message==EM_GETTEXTEX || message==WM_GETTEXT ||
        message==WM_GETTEXTLENGTH || message==WM_CONTEXTMENU || message==WM_LBUTTONDBLCLK ||
        message==WM_NCLBUTTONDOWN || (message==EM_SETSEL && l==-1) ||
        (message==WM_KEYDOWN && (w==VK_END || (w=='A' && GetKeyState(VK_CONTROL)<0)))))
        appendResponseChunk(true);
    if(message==WM_PAINT)paintResponseMatches();
    if(gRichEditModule&&(message==WM_SETFOCUS||message==WM_KILLFOCUS))SendMessageW(h,EM_HIDESELECTION,message==WM_KILLFOCUS&&gResponseFindVisible,0);
    if(message==WM_LBUTTONDBLCLK){
        POINTL point{(short)LOWORD(l),(short)HIWORD(l)};
        LRESULT hit=gRichEditModule?SendMessageW(h,EM_CHARFROMPOS,0,(LPARAM)&point):LOWORD(SendMessageW(h,EM_CHARFROMPOS,0,l));
        if(hit<0)return DefSubclassProc(h,message,w,l);
        LONG offset=0;
        wstring value;
        if(gRichEditModule){
            const auto line=SendMessageW(h,EM_EXLINEFROMCHAR,0,hit);
            const auto start=SendMessageW(h,EM_LINEINDEX,line,0);
            const auto length=SendMessageW(h,EM_LINELENGTH,hit,0);
            if(start<0 || hit<start || hit>=start+length)return DefSubclassProc(h,message,w,l);
            offset=(LONG)start;
            value=responseRange(offset,offset+(LONG)length);
            hit-=offset;
        }else value=responseText();
        auto tab=selectedTab();CHARRANGE range{};
        if(tab&&!tab->rawView&&(size_t)hit<value.size()&&jsonValueSelection(value,(size_t)hit,range)){
            if(!gResponseView.validJson)
                gResponseView.validJson=gResponseView.noticeShown||gResponseView.body.hasFormatting()||isValidJson(gResponseView.body.raw());
            if(*gResponseView.validJson){
                SetFocus(h);SendMessageW(h,EM_SETSEL,offset+range.cpMin,offset+range.cpMax);captureView();return 0;
            }
        }
        auto word=[](wchar_t c){return (c>=L'a'&&c<=L'z')||(c>=L'A'&&c<=L'Z')||(c>=L'0'&&c<=L'9')||c==L'_';};
        if((size_t)hit<value.size()&&word(value[(size_t)hit])){
            size_t begin=(size_t)hit,end=begin+1;while(begin>0&&word(value[begin-1]))--begin;while(end<value.size()&&word(value[end]))++end;
            SetFocus(h);SendMessageW(h,EM_SETSEL,offset+begin,offset+end);captureView();return 0;
        }
    }
    if(message==WM_KEYDOWN&&GetFocus()==h&&GetKeyState(VK_CONTROL)<0&&w=='F'){showResponseFind(true);return 0;}
    if(message==WM_KEYDOWN&&GetKeyState(VK_CONTROL)<0&&w=='A'){
        SendMessageW(h,EM_SETSEL,0,-1);
        return 0;
    }
    return DefSubclassProc(h,message,w,l);
}
void editListCell(int row,int column,bool keyboard) {
    if(column<=0||column>=5)return;commitCellEditor();
    if(row<0||row>=ListView_GetItemCount(gKvList))return;
    if(!keyboard&&column==2&&_wcsicmp(entryCellText(row,3).c_str(),L"file")==0){selectEntryFile(row);SetFocus(gKvList);return;}
    ListView_EnsureVisible(gKvList,row,FALSE);
    ListView_SetItemState(gKvList,-1,0,LVIS_SELECTED|LVIS_FOCUSED);
    ListView_SetItemState(gKvList,row,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);
    RECT bounds{};if(!ListView_GetSubItemRect(gKvList,row,column,LVIR_BOUNDS,&bounds))return;MapWindowPoints(gKvList,gWindow,(POINT*)&bounds,2);
    wstring current=entryCellText(row,column);bool combo=column==3;
    InflateRect(&bounds,-px(combo?8:12),-px(4));
    HFONT font=combo?gEntryTypeFont:gUiFont;
    HDC dc=GetDC(gKvList);auto oldFont=SelectObject(dc,font);TEXTMETRICW metrics{};GetTextMetricsW(dc,&metrics);SelectObject(dc,oldFont);ReleaseDC(gKvList,dc);
    if(!combo){int center=(bounds.top+bounds.bottom)/2;bounds.top=center-metrics.tmHeight/2;bounds.bottom=bounds.top+metrics.tmHeight;}
    gCellEditor=CreateWindowExW(0,combo?L"COMBOBOX":L"EDIT",L"",WS_CHILD|WS_VISIBLE|WS_TABSTOP|WS_CLIPSIBLINGS|(combo?(CBS_DROPDOWN|CBS_OWNERDRAWFIXED|CBS_HASSTRINGS|WS_VSCROLL|WS_CLIPCHILDREN):ES_AUTOHSCROLL),
        bounds.left,bounds.top,bounds.right-bounds.left,combo?px(180):bounds.bottom-bounds.top,gWindow,nullptr,gInstance,nullptr);
    if(!gCellEditor)return;applyFont(gCellEditor,font);
    if(combo){
        SendMessageW(gCellEditor,CB_SETITEMHEIGHT,(WPARAM)-1,metrics.tmHeight);SendMessageW(gCellEditor,CB_SETITEMHEIGHT,0,px(COMBO_ROW_HEIGHT));SendMessageW(gCellEditor,CB_SETDROPPEDWIDTH,px(112),0);
        RECT editor{};GetWindowRect(gCellEditor,&editor);SetWindowPos(gCellEditor,nullptr,bounds.left,(bounds.top+bounds.bottom-(editor.bottom-editor.top))/2,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
    }
    else SendMessageW(gCellEditor,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,0);
    if(combo)for(auto type:{L"string",L"number",L"file"})SendMessageW(gCellEditor,CB_ADDSTRING,0,(LPARAM)type);
    setText(gCellEditor,current);gEditRow=row;gEditColumn=column;gFocusedEntryColumn=column;
    SetWindowSubclass(gCellEditor,cellEditorProc,1,0);
    HWND input=gCellEditor;if(combo){COMBOBOXINFO info{sizeof(info)};if(GetComboBoxInfo(gCellEditor,&info)){
        input=info.hwndItem;SetWindowSubclass(input,cellEditorProc,1,0);RECT client{};GetClientRect(gCellEditor,&client);
        SetWindowPos(input,nullptr,px(CELL_PADDING),(client.bottom-metrics.tmHeight)/2,std::max(1,(int)client.right-px(36)),metrics.tmHeight,SWP_NOZORDER|SWP_NOACTIVATE);
        SendMessageW(input,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,0);
    }}
    SendMessageW(input,EM_SETLIMITTEXT,0,0);SetWindowPos(gCellEditor,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_SHOWWINDOW);
    SetFocus(input);SendMessageW(input,EM_SETSEL,0,-1);
    ListView_RedrawItems(gKvList,row,row);
}
void toggleEntry(int row){ListView_SetCheckState(gKvList,row,ListView_GetCheckState(gKvList,row)==FALSE);}

void refreshEnvironmentButton() {
    setText(gEnvironment,gData.activeEnvironment.empty()?L"选择环境":toWide(gData.activeEnvironment));
    const auto current=gData.environmentHosts.find(gData.activeEnvironment);
    wstring details=current==gData.environmentHosts.end()?L"使用接口原地址":toWide(current->first+" · "+current->second);
    TOOLINFOW tip{sizeof(tip)};tip.uFlags=TTF_IDISHWND|TTF_SUBCLASS;tip.hwnd=gWindow;tip.uId=(UINT_PTR)gEnvironment;
    tip.lpszText=details.data();SendMessageW(gSaveTooltip,TTM_UPDATETIPTEXTW,0,(LPARAM)&tip);
    setText(gUrlHost,current==gData.environmentHosts.end()?L"选择 Host":toWide(current->second));
    if(auto tab=selectedTab())showEffectiveRequestUrl(tab->caseSnapshot?*tab->caseSnapshot:*tab->request);
    RECT client{};GetClientRect(gWindow,&client);layout(client.right,client.bottom);
    InvalidateRect(gEnvironment,nullptr,FALSE);
}

void openEnvironmentPage(bool adding) {
    if(!gEnvironmentsReady)return;
    showEnvironmentPage(gInstance,gWindow,gData,adding,[](const EnvironmentSettings& next){
        return gServices.saveEnvironments(gData,next);
    });
    refreshEnvironmentButton();
    updateDirtyStatus();
}

struct ToolbarMenuRow {
    UINT command;
    wstring label,host;
    bool current=false;
    bool enabled=true;
    bool separator=false;
    bool addressEntry=false;
    int height() const {return px(MENU_ROW_HEIGHT);}
};
HWND gToolbarList{};
std::vector<ToolbarMenuRow> gToolbarRows;
using ToolbarAction=void (*)(const ToolbarMenuRow&);

void drawToolbarMenuRow(const DRAWITEMSTRUCT& item) {
    if(item.itemID>=gToolbarRows.size())return;
    const auto& row=gToolbarRows[item.itemID];
    HDC dc=item.hDC;
    int state=SaveDC(dc);
    RECT rect=item.rcItem;
    FillRect(dc,&rect,gWhiteBrush);
    if(row.separator){RECT line=rect;line.bottom=line.top+1;FillRect(dc,&line,gBorderBrush);}
    RECT hover=rect;InflateRect(&hover,-px(4),-px(2));
    if(row.enabled&&(item.itemState&ODS_SELECTED))fillRoundRect(dc,hover,COLOR_HOVER,HOVER_DIAMETER);
    int cy=(rect.top+rect.bottom)/2;
    rect.left+=px(14);rect.right-=px(12);
    SetBkMode(dc,TRANSPARENT);SelectObject(dc,gUiFont);
    if(row.addressEntry&&row.command!=2){
        RECT mark=rect;mark.right=mark.left+px(18);
        SetTextColor(dc,row.current?COLOR_ENV_CURRENT:COLOR_SECONDARY);
        DrawTextW(dc,row.current?L"●":L"○",1,&mark,DT_SINGLELINE|DT_VCENTER);
        rect.left=mark.right+px(4);
        if(!row.host.empty()){
            RECT name=rect;name.left=name.right-(name.right-name.left)/3;
            SetTextColor(dc,COLOR_SECONDARY);
            DrawTextW(dc,row.label.c_str(),-1,&name,DT_RIGHT|DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
            rect.right=name.left-px(8);
        }
        SetTextColor(dc,COLOR_PRIMARY);
        DrawTextW(dc,(row.host.empty()?row.label:row.host).c_str(),-1,&rect,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
        RestoreDC(dc,state);return;
    }
    if(row.current){
        RECT check=rect;check.left=check.right-px(16);
        SetTextColor(dc,COLOR_ENV_LABEL);
        DrawTextW(dc,L"✓",1,&check,DT_SINGLELINE|DT_RIGHT|DT_VCENTER);
    }
    rect.right-=px(22);
    if(!row.host.empty()){
        RECT badge{rect.left,cy-px(9),rect.left+px(20),cy+px(9)};
        drawEnvironmentBadge(dc,badge,row.label);
        rect.left=badge.right+px(7);
    }
    SetTextColor(dc,row.enabled?(row.host.empty()?COLOR_SECONDARY:COLOR_PRIMARY):COLOR_MENU_DISABLED);
    DrawTextW(dc,row.label.c_str(),-1,&rect,DT_SINGLELINE|DT_VCENTER|DT_NOPREFIX|DT_END_ELLIPSIS);
    RestoreDC(dc,state);
}

LRESULT CALLBACK toolbarListProc(HWND list,UINT msg,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR data){
    if(msg==WM_KILLFOCUS){PostMessageW(list,WM_CLOSE,0,0);return 0;}
    if(msg==WM_KEYDOWN&&w==VK_ESCAPE){DestroyWindow(list);return 0;}
    if(msg==WM_MOUSEMOVE||msg==WM_LBUTTONUP||(msg==WM_KEYDOWN&&w==VK_RETURN)){
        int index;
        if(msg==WM_KEYDOWN)index=(int)SendMessageW(list,LB_GETCURSEL,0,0);
        else{
            LRESULT hit=SendMessageW(list,LB_ITEMFROMPOINT,0,l);
            if(HIWORD(hit))return 0;
            index=LOWORD(hit);
        }
        if(index<0||static_cast<size_t>(index)>=gToolbarRows.size())return 0;
        if(msg==WM_MOUSEMOVE){
            if(index!=SendMessageW(list,LB_GETCURSEL,0,0))SendMessageW(list,LB_SETCURSEL,index,0);
            return 0;
        }
        if(gToolbarRows[index].enabled){
            auto row=gToolbarRows[index];
            DestroyWindow(list);
            reinterpret_cast<ToolbarAction>(data)(row);
        }
        return 0;
    }
    if(msg==WM_NCDESTROY){gToolbarList=nullptr;gToolbarRows.clear();RemoveWindowSubclass(list,toolbarListProc,id);}
    return DefSubclassProc(list,msg,w,l);
}

void showToolbarMenu(HWND anchor,std::vector<ToolbarMenuRow> rows,ToolbarAction action){
    if(gToolbarList)DestroyWindow(gToolbarList);
    if(gOverflowList)DestroyWindow(gOverflowList);
    RECT button{};GetWindowRect(anchor,&button);
    MONITORINFO monitor{sizeof(monitor)};GetMonitorInfoW(MonitorFromWindow(anchor,MONITOR_DEFAULTTONEAREST),&monitor);
    RECT work=monitor.rcWork;
    int width=px(184),height=2*px(TAB_POPUP_RADIUS);
    for(const auto& row:rows)height+=row.height();
    if(anchor==gEnvironmentMenu){
        RECT selector{};GetWindowRect(gEnvironment,&selector);
        width=button.right-selector.left;
        HDC dc=GetDC(anchor);auto font=SelectObject(dc,gUiFont);
        for(const auto& row:rows){
            SIZE label{};GetTextExtentPoint32W(dc,row.label.c_str(),static_cast<int>(row.label.size()),&label);
            int padding=14+12+22+(row.host.empty()?0:27)+2*TAB_POPUP_RADIUS;
            width=std::max(width,static_cast<int>(label.cx)+px(padding));
        }
        SelectObject(dc,font);ReleaseDC(anchor,dc);
        width=std::min(width,px(240));
    }
    if(anchor==gUrlHost)width=px(470);
    if(anchor==gSaveMore)width=px(224);
    width=std::min<int>(width,work.right-work.left);
    height=std::min<int>(height,std::max(work.bottom-button.bottom,button.top-work.top));
    int x=std::clamp<int>(anchor==gUrlHost?button.left:button.right-width,work.left,work.right-width);
    int y=button.bottom+height<=work.bottom?button.bottom:button.top-height;
    HWND list=CreateWindowExW(WS_EX_TOOLWINDOW,L"LISTBOX",textOf(anchor).c_str(),WS_POPUP|WS_VSCROLL|LBS_NOINTEGRALHEIGHT|LBS_OWNERDRAWVARIABLE|LBS_HASSTRINGS,
        x,y,width,height,gWindow,nullptr,gInstance,nullptr);
    if(!list)return;
    gToolbarList=list;gToolbarRows=std::move(rows);
    SetWindowSubclass(list,toolbarListProc,1,reinterpret_cast<DWORD_PTR>(action));
    applyFont(list);applyPopupFrame(list,width,height);
    int selected=0;
    for(const auto& row:gToolbarRows){
        auto index=SendMessageW(list,LB_ADDSTRING,0,reinterpret_cast<LPARAM>(row.label.c_str()));
        SendMessageW(list,LB_SETITEMHEIGHT,index,row.height());
        if(row.current)selected=static_cast<int>(index);
    }
    SendMessageW(list,LB_SETCURSEL,selected,0);ShowWindow(list,SW_SHOW);SetFocus(list);
}

void showEnvironmentMenu(bool fromAddress=false) {
    if(!gEnvironmentsReady)return;
    constexpr UINT original=1,add=2,firstEnvironment=3;
    std::vector<ToolbarMenuRow> rows={{original,L"使用接口原地址",{},gData.activeEnvironment.empty()}};
    UINT id=firstEnvironment;
    for(const auto& [name,host]:gData.environmentHosts)
        rows.push_back({id++,toWide(name),toWide(host),name==gData.activeEnvironment});
    rows.push_back({add,L"添加环境…",{},false,true,true});
    for(auto& row:rows)row.addressEntry=fromAddress;
    showToolbarMenu(fromAddress?gUrlHost:gEnvironmentMenu,std::move(rows),[](const ToolbarMenuRow& row){
        if(row.command==add){openEnvironmentPage(true);return;}
        EnvironmentSettings next=gData;
        next.activeEnvironment=row.command==original?string{}:toUtf8(row.label);
        if(next.activeEnvironment==gData.activeEnvironment)return;
        if(!gServices.saveEnvironments(gData,next)){
            MessageBoxW(gWindow,L"环境配置已变更或无法写入，请检查文件并重新打开工作区。",L"切换环境",MB_OK|MB_ICONWARNING);return;
        }
        gData.activeEnvironment=next.activeEnvironment;
        refreshEnvironmentButton();updateDirtyStatus();
    });
}

RequestSnapshot snapshotCurrent() {
    commitCellEditor();saveEditor();auto tab=selectedTab();auto& r=tab->caseSnapshot?*tab->caseSnapshot:*tab->request;
    RequestSnapshot snapshot{r.method,r.url,r.query,r.headers,r.bodyType,r.body,r.formFields};
    ParsedUrlQuery draft=parseUrlQuery(r.url);if(draft.hasQuery&&!draft.complete)snapshot.query.clear();
    auto environment=gData.environmentHosts.find(gData.activeEnvironment);
    if(environment!=gData.environmentHosts.end())snapshot.url=resolveEnvironmentUrl(snapshot.url,environment->second);
    return snapshot;
}
bool matchesResponse(const TabState& tab,const RequestSnapshot& current) {
    return tab.responseRequest && sameRequestForResponse(*tab.responseRequest,current);
}

// The naming dialog pumps messages. Capture the editable request and its matching
// response together before another HTTP completion can replace either snapshot.
std::unique_ptr<ApiRequestCase> captureCaseDraft(const TabState& tab,bool matched) {
    auto saved=std::make_unique<ApiRequestCase>();
    RequestContent::copyFields(*tab.request,*saved);
    if(matched){
        saved->responseSummary = toUtf8(tab.responseSummary);
        saved->responseBody = tab.responseBody;
        saved->responseHeaders = tab.responseHeaders;
    }
    return saved;
}

void saveCaseDraft(const std::shared_ptr<TabState>& tab,const wstring& name,std::unique_ptr<ApiRequestCase> saved) {
    saved->id=newId();saved->name=toUtf8(name);
    SaveSelection selection;
    selection.cases.insert(saved->id);
    auto* draft=saved.get();
    const auto previousSaveError=tab->saveError;
    tab->request->cases.push_back(std::move(saved));
    gSidebar.appendCase(*tab->request, *draft);
    if (!saveSelection(std::move(selection), false)) {
        // Keep the failed transaction editable. Save retries the same ID,
        // and the normal discard path removes this unsaved case.
        auto error=std::exchange(tab->saveError,previousSaveError);
        openRequest(tab->request,draft,false);
        selectTreeTab(selectedTab(), TreeScroll::KeepPosition);
        selectedTab()->saveError=std::move(error);
        refreshValidation(*selectedTab());
        updateDirtyStatus();
    }
}

void saveCurrentAsCase() {
    if(!finishSave())return;
    auto tab=selectedTab();
    if(!tab||tab->requestCase)return;
    const bool matched=matchesResponse(*tab,snapshotCurrent());
    auto draft=captureCaseDraft(*tab,matched);
    bool stale=!tab->responseSummary.empty()&&!matched;
    wstring suggested=L"新用例";
    if(matched&&!tab->oldResponse&&!tab->responseSummary.empty()){
        suggested=trimWide(tab->responseSummary.substr(0,tab->responseSummary.find(L"    ")));
    }
    wstring name;
    if(!prompt(L"保存用例",stale?L"参数已修改，本次仅保存请求。请输入用例名称：":L"请输入用例名称：",suggested,name))return;
    saveCaseDraft(tab,name,std::move(draft));
}

void selectJsonError(const string& source,size_t offset) {
    if(offset==string::npos || gBodyOwner.expired())return;
    auto prefix=toWide(source.substr(0,offset));
    if(gBodyShowsNuls)codeEditor::escapeBodyNuls(prefix);
    // Rich Edit counts each CRLF paragraph break as one selection position.
    LONG start=(LONG)prefix.size();
    if(gRichEditModule)for(size_t i=1;i<prefix.size();++i)if(prefix[i-1]==L'\r'&&prefix[i]==L'\n')--start;
    int length=offset==source.size()?0:((unsigned char)source[offset]>=0xF0?2:1);
    SetFocus(gBody);SendMessageW(gBody,EM_SETSEL,start,start+length);SendMessageW(gBody,EM_SCROLLCARET,0,0);
}

wstring validateJsonBody(const string& body,JsonCheck check,size_t* offset=nullptr,string* formatted=nullptr) {
    if(check==JsonCheck::Compress) {
        if(body.size()>JsonExpandedByteLimit)return L"JSON 内容超过 8 MB，无法压缩。";
    } else if(body.size()>2*1024*1024) {
        return check==JsonCheck::Format?L"JSON 内容超过 2 MB，无法格式化。":L"JSON 内容超过 2 MB，无法发送。";
    }
    if(body.find_first_not_of(" \r\n\t")==string::npos)
        return check==JsonCheck::Send?L"":L"JSON 内容不能为空。";
    if(formatted)return formatJsonForEditor(body,check==JsonCheck::Compress,*formatted,offset);
    return jsonValidationMessage(body,true,offset);
}

void scheduleJsonRecheck(){
    auto tab=selectedTab();
    if(!tab||tab->jsonCheck==JsonCheck::None)return;
    tab->jsonRecheckPending=true;
    SetTimer(gWindow,JSON_RECHECK_TIMER,350,nullptr);
}

void recheckEditedJson(){
    KillTimer(gWindow,JSON_RECHECK_TIMER);
    for(auto& tab:gTabs){
        if(!tab->jsonRecheckPending)continue;
        if(tab==selectedTab()&&gBodyImeComposing){SetTimer(gWindow,JSON_RECHECK_TIMER,350,nullptr);continue;}
        tab->jsonRecheckPending=false;
        if(tab->jsonCheck==JsonCheck::None)continue;
        if (tab == selectedTab()) syncBodyDraft(*tab);
        const auto& request=tab->caseSnapshot?*tab->caseSnapshot:*tab->request;
        wstring error=request.bodyType=="JSON"?validateJsonBody(request.body.text(),tab->jsonCheck):L"";
        if(error.empty())tab->jsonCheck=JsonCheck::None;
        if(error==tab->validation)continue;
        tab->validation=std::move(error);
        refreshValidation(*tab);
    }
}

void formatCurrentJson(bool compact) {
    auto tab=selectedTab();if(!tab || gBodyOwner.lock()!=tab)return;
    tab->jsonRecheckPending = false;
    syncBodyDraft(*tab,!gRichEditModule);
    const auto& source=(tab->caseSnapshot?*tab->caseSnapshot:*tab->request).body.text();
    const auto check=compact?JsonCheck::Compress:JsonCheck::Format;
    string result;
    size_t offset=string::npos;
    if(auto error=validateJsonBody(source,check,&offset,&result);!error.empty()){
        tab->jsonCheck=check;tab->validation=std::move(error);
        refreshValidation(*tab);selectJsonError(source,offset);return;
    }
    tab->jsonCheck=JsonCheck::None;
    wstring formatted=toWide(result);
    if(gBodyShowsNuls)codeEditor::escapeBodyNuls(formatted);
    const LRESULT limit=SendMessageW(gBody,EM_GETLIMITTEXT,0,0);
    if(formatted.size()>(size_t)limit)SendMessageW(gBody,EM_SETLIMITTEXT,formatted.size(),0);
    gStyledJson.clear();
    tab->validation.clear();refreshValidation(*tab);SendMessageW(gBody,EM_SETSEL,0,-1);SendMessageW(gBody,EM_REPLACESEL,TRUE,(LPARAM)formatted.c_str());
    if(formatted.size()>(size_t)limit)SendMessageW(gBody,EM_SETLIMITTEXT,(WPARAM)limit,0);
    SendMessageW(gBody,EM_SETSEL,0,0);updateBodyAppearance();SetFocus(gBody);saveEditor();scheduleSave();
}
void showPendingRequest(TabState& tab) {
    tab.cancel=false;tab.sending=true;tab.started=std::chrono::steady_clock::now();
    tab.summary=L"请求中";tab.oldResponse=!tab.responseSummary.empty();
    tab.jsonCheck=JsonCheck::None;tab.validation.clear();tab.networkError.clear();
    refreshValidation(tab);setVisible(gSend,false);setVisible(gCancel,true);
    EnableWindow(gCancel,TRUE);setText(gCancel,L"取消");
    // Keep the previous response, selection and search highlights in place until new data arrives.
    updateResponseSummary();
    InvalidateRect(gRequestTabs,nullptr,FALSE);
    UpdateWindow(gRequestTabs);
    UpdateWindow(gSummary);
}
void sendCurrent() {
    auto tab=selectedTab();if(!tab||tab->sending||gClosingPrompt)return;
    RequestSnapshot request=snapshotCurrent();captureView();
    wstring error;HWND invalidControl=gUrl;size_t offset=string::npos;
    if(!isValidHttpUrl(request))error=L"请输入完整的 HTTP 或 HTTPS 请求地址。";
    if(error.empty()&&request.bodyType=="JSON"){
        invalidControl=gBody;
        error=validateJsonBody(request.body.text(),JsonCheck::Send,&offset);
    }
    if(!error.empty()){
        tab->jsonCheck=invalidControl==gBody?JsonCheck::Send:JsonCheck::None;
        tab->validation=error;
        if(invalidControl==gBody){gEditorPage=tab->editorPage=2;TabCtrl_SetCurSel(gEditorTabs,2);showEditorPage();}
        refreshValidation(*tab);SetFocus(invalidControl);selectJsonError(request.body.text(),offset);return;
    }
    if(tab->worker.joinable())tab->worker.join();
    tab->workerFinished=false;
    showPendingRequest(*tab);
    SetTimer(gWindow,REQUEST_TIMER,100,nullptr);
    auto keep=tab;tab->worker=std::thread([keep,request=std::move(request)]() mutable {
        auto completion=new HttpCompletion();completion->tab=keep;
        completion->result = executeHttp(request, keep->cancel, &keep->activeRequest, ResponseMode::Compact,
                                         HttpTimeouts::fromEnvironment());
        completion->request=std::move(request);
        if(!PostMessageW(gWindow,WM_HTTP_DONE,(WPARAM)completion,0))delete completion;
        keep->workerFinished=true;
    });
}
void cancelCurrent() {
    auto tab=selectedTab();if(!tab||!tab->sending||tab->cancel)return;
    tab->cancelNow();
    tab->summary=L"正在取消";setText(gCancel,L"正在取消");EnableWindow(gCancel,FALSE);
    updateResponseSummary();
}
void moveFocus(HWND from,bool backwards) {
    std::vector<HWND> order={gSearch,gClearSearch,gAddFolder,gTree,gRequestTabs,gTabOverflow,gEnvironment,gEnvironmentMenu,gMethod,gUrlHost,gUrl,gSend,gCancel,gSave,gSaveMore,
        gEditorTabs,gBodyType,gFormat,gCompress,gKvList,gBody,gResponseTabs,gResponseMode,gResponseFind,
        gResponseFindEdit,gResponseFindPrev,gResponseFindNext,gResponseFindClose,gResponseBody,gResponseHeaders,gEmptyNewRequest};
    order.erase(std::remove_if(order.begin(),order.end(),[](HWND control){return !control||!IsWindowVisible(control)||!IsWindowEnabled(control);}),order.end());
    if(order.empty())return;auto current=std::find(order.begin(),order.end(),from);
    int index=current==order.end()?(backwards?0:-1):(int)std::distance(order.begin(),current);
    index=(index+(backwards?-1:1)+(int)order.size())%(int)order.size();SetFocus(order[(size_t)index]);
}
void switchRequestTab(bool backwards) {
    if(gTabs.empty())return;commitCellEditor();saveEditor();captureView();
    gSelectedTab=(gSelectedTab+(backwards?-1:1)+(int)gTabs.size())%(int)gTabs.size();
    refreshTabSelection();
}

HWND child(const wchar_t* cls,const wchar_t* label,DWORD style,int id,DWORD ex=0) {
    bool focusable=wcscmp(cls,L"STATIC")!=0&&wcscmp(cls,L"SCROLLBAR")!=0;
    HWND h=CreateWindowExW(ex,cls,label,WS_CHILD|WS_VISIBLE|(focusable?WS_TABSTOP:0)|style,0,0,10,10,gWindow,(HMENU)(INT_PTR)id,gInstance,nullptr);applyFont(h);return h;
}
LRESULT CALLBACK searchProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR) {
    if (message == WM_IME_STARTCOMPOSITION) {
        gSearchComposing = true;
        KillTimer(gWindow, SIDEBAR_SEARCH_TIMER);
    }
    if (gSearchComposing && (message == WM_IME_ENDCOMPOSITION || message == WM_KILLFOCUS)) {
        gSearchComposing = false;
        scheduleSidebarSearch();
    }
    if(!gSearchComposing&&message==WM_CHAR&&(w==VK_RETURN||w==VK_ESCAPE))return 0;
    if(!gSearchComposing&&message==WM_KEYDOWN&&(w==VK_UP||w==VK_DOWN||w==VK_RETURN||w==VK_ESCAPE)){
        auto query=trimWide(textOf(h));
        if(!query.empty()){
            if(w==VK_ESCAPE){SendMessageW(gWindow,WM_COMMAND,IDC_CLEAR_SEARCH,0);return 0;}
            if (gRenderedSearch != query || gSidebar.hasEdits()) refreshSidebar();
            auto item=TreeView_GetSelection(gTree);
            bool backward=w==VK_UP;
            if(!item)item=TreeView_GetRoot(gTree);
            else if(w!=VK_RETURN)item=backward?TreeView_GetPrevVisible(gTree,item):TreeView_GetNextVisible(gTree,item);
            while(item){
                TVITEMW info{};info.hItem=item;info.mask=TVIF_PARAM;TreeView_GetItem(gTree,&info);
                auto ref=(NodeRef*)info.lParam;
                if(ref&&ref->searchHit){
                    gSelectingTree=true;TreeView_SelectItem(gTree,item);TreeView_EnsureVisible(gTree,item);gSelectingTree=false;
                    if(w==VK_RETURN){
                        openRequest(ref->ownerRequest,ref->kind==NodeRef::Kind::Case?(ApiRequestCase*)ref->value:nullptr);
                        SetFocus(gUrl);
                    }
                    break;
                }
                item=backward?TreeView_GetPrevVisible(gTree,item):TreeView_GetNextVisible(gTree,item);
            }
            return 0;
        }
    }
    LRESULT result=DefSubclassProc(h,message,w,l);
    if(message==WM_SETFOCUS||message==WM_KILLFOCUS)InvalidateRect(gSearchFrame,nullptr,FALSE);
    if(message==WM_PAINT){
        HDC dc=GetDC(h);HPEN pen=CreatePen(PS_SOLID,px(1),COLOR_SECONDARY);auto oldPen=(HPEN)SelectObject(dc,pen);auto oldBrush=(HBRUSH)SelectObject(dc,GetStockObject(NULL_BRUSH));
        RECT client{};GetClientRect(h,&client);int centerY=client.bottom/2;Ellipse(dc,px(9),centerY-px(5),px(19),centerY+px(5));MoveToEx(dc,px(17),centerY+px(3),nullptr);LineTo(dc,px(22),centerY+px(8));
        SelectObject(dc,oldBrush);SelectObject(dc,oldPen);DeleteObject(pen);ReleaseDC(h,dc);
    }
    return result;
}
LRESULT CALLBACK searchFrameProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR) {
    if(message==WM_LBUTTONDOWN){SetFocus(gSearch);return 0;}
    if(message==WM_SETCURSOR){SetCursor(LoadCursorW(nullptr,IDC_IBEAM));return TRUE;}
    LRESULT result=DefSubclassProc(h,message,w,l);
    if(message==WM_NCDESTROY)RemoveWindowSubclass(h,searchFrameProc,id);
    return result;
}
LRESULT CALLBACK urlProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR) {
    if(message==WM_CHAR&&w==VK_RETURN)return 0;
    if(message==WM_SETFOCUS||message==WM_KILLFOCUS){InvalidateRect(gMethod,nullptr,FALSE);InvalidateRect(gUrlFrame,nullptr,FALSE);InvalidateRect(h,nullptr,FALSE);}
    LRESULT result=DefSubclassProc(h,message,w,l);
    if(message==WM_PAINT&&GetFocus()!=h&&GetWindowTextLengthW(h)==0){
        HDC dc=GetDC(h);RECT textRect{};SendMessageW(h,EM_GETRECT,0,(LPARAM)&textRect);HGDIOBJ oldFont=SelectObject(dc,gCodeFont);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,COLOR_DISABLED_TEXT);
        DrawTextW(dc,L"https://api.example.com",-1,&textRect,DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);SelectObject(dc,oldFont);ReleaseDC(h,dc);
    }
    return result;
}
void selectRequestMethod(const wchar_t* method) {
    auto tab=selectedTab();if(!tab)return;
    auto& request=tab->caseSnapshot?*tab->caseSnapshot:*tab->request;
    string chosen=toUtf8(method);if(request.method==chosen)return;
    request.method=chosen;selectComboText(gMethod,method);
    if (!gRenderedSearch.empty() && !tab->requestCase) gSidebar.markEdited(&request);
    refreshRequestTabs();scheduleSave();InvalidateRect(gMethod,nullptr,TRUE);
}
LRESULT CALLBACK requestToolbarButtonProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR) {
    if(message==WM_ERASEBKGND&&(h==gUrlHost||h==gSave||h==gSaveMore||h==gEnvironment||h==gEnvironmentMenu))return 1;
    if(message==WM_MOUSEMOVE&&IsWindowEnabled(h)&&gRequestToolbarHot!=h){
        HWND previous=gRequestToolbarHot;gRequestToolbarHot=h;
        if(previous)InvalidateRect(previous,nullptr,FALSE);InvalidateRect(h,nullptr,FALSE);
        TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,h,0};TrackMouseEvent(&track);
    }
    if(message==WM_MOUSELEAVE||((message==WM_ENABLE||message==WM_SHOWWINDOW)&&!w)||message==WM_NCDESTROY){
        if(gRequestToolbarHot==h){gRequestToolbarHot=nullptr;InvalidateRect(h,nullptr,FALSE);}
    }
    LRESULT result=DefSubclassProc(h,message,w,l);
    if(message==WM_SETFOCUS||message==WM_KILLFOCUS||message==WM_UPDATEUISTATE){
        InvalidateRect(h,nullptr,FALSE);if(h==gMethod)InvalidateRect(gUrlFrame,nullptr,FALSE);
    }
    if(message==WM_NCDESTROY)RemoveWindowSubclass(h,requestToolbarButtonProc,id);
    return result;
}
LRESULT CALLBACK addFolderProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR) {
    if(message==WM_MOUSEMOVE&&IsWindowEnabled(h)&&!gAddFolderHot){
        gAddFolderHot=true;InvalidateRect(h,nullptr,FALSE);
        TRACKMOUSEEVENT tracking{sizeof(tracking),TME_LEAVE,h,0};TrackMouseEvent(&tracking);
    }
    if(message==WM_MOUSELEAVE||((message==WM_ENABLE||message==WM_SHOWWINDOW)&&!w)||message==WM_NCDESTROY){
        gAddFolderHot=false;InvalidateRect(h,nullptr,FALSE);
    }
    LRESULT result=DefSubclassProc(h,message,w,l);
    if(message==WM_SETFOCUS||message==WM_KILLFOCUS)InvalidateRect(h,nullptr,FALSE);
    if(message==WM_NCDESTROY)RemoveWindowSubclass(h,addFolderProc,id);
    return result;
}
LRESULT CALLBACK responseToolbarButtonProc(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR) {
    if(message==WM_MOUSEMOVE&&IsWindowEnabled(h)&&gResponseToolbarHot!=h){
        HWND previous=gResponseToolbarHot;gResponseToolbarHot=h;
        if(previous)InvalidateRect(previous,nullptr,FALSE);InvalidateRect(h,nullptr,FALSE);
        TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,h,0};TrackMouseEvent(&track);
    }
    if(message==WM_MOUSELEAVE||((message==WM_ENABLE||message==WM_SHOWWINDOW)&&!w)||message==WM_NCDESTROY){
        if(gResponseToolbarHot==h){gResponseToolbarHot=nullptr;InvalidateRect(h,nullptr,FALSE);}
    }
    if(message==WM_NCDESTROY)RemoveWindowSubclass(h,responseToolbarButtonProc,id);
    return DefSubclassProc(h,message,w,l);
}
HWND createResponseEditor(int id) {
    HWND editor=child(gRichEditModule?MSFTEDIT_CLASS:L"EDIT",L"",
        ES_MULTILINE|ES_READONLY|ES_NOHIDESEL|ES_AUTOHSCROLL|WS_VSCROLL|WS_HSCROLL,id);
    if(!editor)return nullptr;
    setVisible(editor,false);
    applyFont(editor,gCodeFont);
    // The formatted response can exceed the 5 MiB network limit after
    // indentation and Windows line endings. Appends respect the edit limit.
    SendMessageW(editor,EM_SETLIMITTEXT,RESPONSE_EDIT_LIMIT,0);
    SetWindowSubclass(editor,responseBodyProc,7,0);
    attachFlatSurface(editor);
    if(gRichEditModule){
        codeEditor::initialize(editor);
        SendMessageW(editor,EM_SETUNDOLIMIT,0,0);
    }
    return editor;
}
void createControls() {
    gSearchFrame=child(L"STATIC",L"",SS_OWNERDRAW|SS_NOTIFY|WS_CLIPSIBLINGS,IDC_SEARCH_FRAME);SetWindowSubclass(gSearchFrame,searchFrameProc,15,0);
    gSearch=child(L"EDIT",L"",ES_MULTILINE|ES_AUTOHSCROLL,IDC_SEARCH);SetWindowSubclass(gSearch,searchProc,5,0);
    gAddFolder=child(L"BUTTON",L"+",BS_OWNERDRAW,IDC_ADD_FOLDER);SetWindowSubclass(gAddFolder,addFolderProc,14,0);
    gSidebarDivider=child(L"STATIC",L"",SS_LEFT,IDC_SIDEBAR_DIVIDER);
    gTree=child(WC_TREEVIEWW,L"",TVS_SHOWSELALWAYS|TVS_FULLROWSELECT|TVS_TRACKSELECT|TVS_NOHSCROLL,IDC_TREE,0);TreeView_SetExtendedStyle(gTree,TVS_EX_DOUBLEBUFFER,TVS_EX_DOUBLEBUFFER);
    gSearchEmpty=child(L"STATIC",L"未找到匹配的接口",SS_CENTER,IDC_SEARCH_EMPTY);
    gClearSearch=child(L"BUTTON",L"清除搜索",BS_PUSHBUTTON,IDC_CLEAR_SEARCH);
    SetWindowSubclass(gTree,treeExpansionProc,1,0);
    // Keep the tab control and its custom scrollbar in adjacent rectangles.
    // Overlapping sibling windows can briefly expose one another while the tab
    // window moves on every drag frame, which makes the thumb appear to flash.
    gRequestTabs=child(WC_TABCONTROLW,L"",TCS_TABS|TCS_SINGLELINE,IDC_REQUEST_TABS);SendMessageW(gRequestTabs,TCM_SETITEMSIZE,0,MAKELPARAM(0,px(REQUEST_TAB_HEIGHT-4)));SendMessageW(gRequestTabs,TCM_SETPADDING,0,MAKELPARAM(px(REQUEST_TAB_HORIZONTAL_PADDING),px(4)));SetWindowSubclass(gRequestTabs,requestTabsProc,3,0);
    gTabOverflow=child(L"BUTTON",L"···",BS_OWNERDRAW,IDC_TAB_OVERFLOW);SetWindowSubclass(gTabOverflow,requestToolbarButtonProc,19,0);SetWindowSubclass(gTabOverflow,tabOverflowProc,8,0);ShowWindow(gTabOverflow,SW_HIDE);
    gMethod=child(L"COMBOBOX",L"",CBS_DROPDOWNLIST|CBS_OWNERDRAWFIXED|CBS_HASSTRINGS,IDC_METHOD);
    for(auto method:{L"GET",L"POST",L"PUT",L"PATCH",L"DELETE",L"HEAD",L"OPTIONS"})SendMessageW(gMethod,CB_ADDSTRING,0,(LPARAM)method);
    SendMessageW(gMethod,CB_SETCURSEL,0,0);sizeMethodDropdown();
    SetWindowSubclass(gMethod,dropdownProc,17,0);
    gUrlFrame=child(L"STATIC",L"",SS_OWNERDRAW|WS_CLIPSIBLINGS,IDC_URL_FRAME);
    gUrlHost=child(L"BUTTON",L"选择 Host",BS_OWNERDRAW,IDC_URL_HOST);
    SetWindowPos(gUrlFrame,HWND_BOTTOM,0,0,0,0,SWP_NOSIZE|SWP_NOMOVE|SWP_NOACTIVATE);
    const wchar_t* urlClass=gRichEditModule?MSFTEDIT_CLASS:L"EDIT";
    gUrl=child(urlClass,L"",ES_MULTILINE|ES_AUTOHSCROLL,IDC_URL);
    if(gRichEditModule){SendMessageW(gUrl,EM_SETTEXTMODE,TM_PLAINTEXT|TM_MULTILEVELUNDO,0);SendMessageW(gUrl,EM_SETEVENTMASK,0,ENM_CHANGE);}
    applyFont(gUrl,gCodeFont);SendMessageW(gUrl,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,MAKELPARAM(0,0));SetWindowSubclass(gUrl,urlProc,6,0);
    gEnvironment=child(L"BUTTON",L"选择环境",BS_OWNERDRAW,IDC_ENVIRONMENT);
    gEnvironmentMenu=child(L"BUTTON",L"管理环境",BS_OWNERDRAW,IDC_ENVIRONMENT_MENU);
    gSave=child(L"BUTTON",L"保存",BS_OWNERDRAW,IDC_SAVE);gSaveMore=child(L"BUTTON",L"更多保存选项",BS_OWNERDRAW,IDC_SAVE_MORE);
    gSaveTooltip=CreateWindowExW(WS_EX_TOPMOST,TOOLTIPS_CLASSW,nullptr,WS_POPUP|TTS_ALWAYSTIP|TTS_NOPREFIX,CW_USEDEFAULT,CW_USEDEFAULT,CW_USEDEFAULT,CW_USEDEFAULT,gWindow,nullptr,gInstance,nullptr);
    TOOLINFOW saveTool{sizeof(saveTool)};saveTool.uFlags=TTF_IDISHWND|TTF_SUBCLASS;saveTool.hwnd=gWindow;saveTool.uId=(UINT_PTR)gSave;saveTool.lpszText=(LPWSTR)L"保存当前接口或用例及目录结构变更 (Ctrl+S)";SendMessageW(gSaveTooltip,TTM_ADDTOOLW,0,(LPARAM)&saveTool);
    gSend=child(L"BUTTON",L"发送",BS_OWNERDRAW,IDC_SEND);gCancel=child(L"BUTTON",L"取消",BS_OWNERDRAW,IDC_CANCEL);
    for(HWND button:{gUrlHost,gEnvironment,gEnvironmentMenu,gSave,gSaveMore,gSend,gCancel})SetWindowSubclass(button,requestToolbarButtonProc,13,0);
    gEditorTabs=child(WC_TABCONTROLW,L"",TCS_TABS|TCS_SINGLELINE|TCS_FIXEDWIDTH,IDC_EDITOR_TABS);SendMessageW(gEditorTabs,TCM_SETITEMSIZE,0,MAKELPARAM(px(SECTION_TAB_WIDTH),px(SECTION_TAB_HEIGHT)));for(auto label:{L"Params",L"Headers",L"Body"}){TCITEMW item{};item.mask=TCIF_TEXT;item.pszText=(LPWSTR)label;TabCtrl_InsertItem(gEditorTabs,TabCtrl_GetItemCount(gEditorTabs),&item);}
    SetWindowSubclass(gEditorTabs,sectionTabsProc,11,0);
    gKvList=child(WC_LISTVIEWW,L"",LVS_REPORT|LVS_SINGLESEL|WS_CLIPSIBLINGS,IDC_KV_LIST);ListView_SetExtendedListViewStyle(gKvList,LVS_EX_DOUBLEBUFFER|LVS_EX_CHECKBOXES|LVS_EX_LABELTIP);addListColumns(gKvList,true);
    SetWindowSubclass(gKvList,kvListProc,2,0);
    SetWindowSubclass(ListView_GetHeader(gKvList),entryHeaderProc,12,0);updateEntryMetrics();
    gBodyType=child(L"COMBOBOX",L"",CBS_DROPDOWNLIST|CBS_OWNERDRAWFIXED|CBS_HASSTRINGS,IDC_BODY_TYPE);
    for(auto type:{L"None",L"JSON",L"Form URL Encoded",L"Multipart Form Data",L"Raw"})SendMessageW(gBodyType,CB_ADDSTRING,0,(LPARAM)type);
    SendMessageW(gBodyType,CB_SETITEMHEIGHT,(WPARAM)-1,px(BODY_TYPE_HEIGHT));SendMessageW(gBodyType,CB_SETITEMHEIGHT,0,px(COMBO_ROW_HEIGHT));
    SetWindowSubclass(gBodyType,dropdownProc,17,0);
    gFormat=child(L"BUTTON",L"格式化",BS_OWNERDRAW,IDC_FORMAT);gCompress=child(L"BUTTON",L"压缩",BS_OWNERDRAW,IDC_COMPRESS);
    for(HWND button:{gFormat,gCompress})SetWindowSubclass(button,requestToolbarButtonProc,13,0);
    gBody=child(gRichEditModule?MSFTEDIT_CLASS:L"EDIT",L"",ES_MULTILINE|ES_AUTOVSCROLL|ES_AUTOHSCROLL|ES_WANTRETURN|WS_VSCROLL|WS_HSCROLL,IDC_BODY);applyFont(gBody,gCodeFont);SendMessageW(gBody,EM_SETLIMITTEXT,2*1024*1024,0);SetWindowSubclass(gBody,bodyEditorProc,18,0);attachFlatSurface(gBody);
    if(gRichEditModule){codeEditor::initialize(gBody);SendMessageW(gBody,EM_SETEVENTMASK,0,ENM_CHANGE);}
    gBodyNone=child(L"STATIC",L"当前请求不发送请求体。",SS_CENTER,IDC_BODY_NONE);
    gValidation=child(L"STATIC",L"",SS_LEFT,IDC_VALIDATION);gSummary=child(L"STATIC",L"",SS_OWNERDRAW|SS_NOTIFY,IDC_SUMMARY);
    gResponseTabs=child(WC_TABCONTROLW,L"",TCS_TABS|TCS_SINGLELINE|TCS_FIXEDWIDTH,IDC_RESPONSE_TABS);SendMessageW(gResponseTabs,TCM_SETITEMSIZE,0,MAKELPARAM(px(SECTION_TAB_WIDTH),px(SECTION_TAB_HEIGHT)));for(auto label:{L"Body",L"Headers"}){TCITEMW item{};item.mask=TCIF_TEXT;item.pszText=(LPWSTR)label;TabCtrl_InsertItem(gResponseTabs,TabCtrl_GetItemCount(gResponseTabs),&item);}
    SetWindowSubclass(gResponseTabs,sectionTabsProc,11,0);
    gResponseBody=createResponseEditor(IDC_RESPONSE_BODY);
    gResponseModeDivider=child(L"STATIC",L"",SS_OWNERDRAW,IDC_RESPONSE_MODE_DIVIDER);
    gResponseMode=child(L"BUTTON",L"格式化",BS_OWNERDRAW,IDC_RESPONSE_MODE);
    gResponseFind=child(L"BUTTON",L"查找",BS_OWNERDRAW,IDC_RESPONSE_FIND);
    for(HWND button:{gResponseMode,gResponseFind})SetWindowSubclass(button,responseToolbarButtonProc,10,0);
    gResponseHeaders=child(WC_LISTVIEWW,L"",LVS_REPORT|LVS_SINGLESEL,IDC_RESPONSE_HEADERS);ListView_SetExtendedListViewStyle(gResponseHeaders,LVS_EX_FULLROWSELECT|LVS_EX_DOUBLEBUFFER);addListColumns(gResponseHeaders,false);
    SetWindowSubclass(gResponseHeaders,responseHeadersProc,4,0);attachFlatSurface(gResponseHeaders);
    gResponseFindPanel=CreateWindowExW(WS_EX_CONTROLPARENT,L"FeatherApiResponseFind",L"",WS_CHILD|WS_VISIBLE|WS_CLIPCHILDREN|WS_CLIPSIBLINGS,0,0,10,10,gWindow,(HMENU)(INT_PTR)IDC_RESPONSE_FIND_PANEL,gInstance,nullptr);
    gResponseFindEdit=CreateWindowExW(0,L"EDIT",L"",WS_CHILD|WS_VISIBLE|WS_TABSTOP|ES_AUTOHSCROLL,0,0,10,10,gResponseFindPanel,(HMENU)(INT_PTR)IDC_RESPONSE_FIND_EDIT,gInstance,nullptr);applyFont(gResponseFindEdit);SetWindowSubclass(gResponseFindEdit,responseFindEditProc,9,0);
    SendMessageW(gResponseFindEdit,EM_SETCUEBANNER,TRUE,(LPARAM)L"在响应中查找");
    SendMessageW(gResponseFindEdit,EM_SETLIMITTEXT,5*1024*1024,0);
    gFindStatus=CreateWindowW(L"STATIC",L"",WS_CHILD|WS_VISIBLE|SS_CENTER|SS_CENTERIMAGE,0,0,10,10,gResponseFindPanel,(HMENU)(INT_PTR)IDC_FIND_STATUS,gInstance,nullptr);applyFont(gFindStatus);
    auto findButton=[&](const wchar_t* label,int id){HWND button=CreateWindowW(L"BUTTON",label,WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_OWNERDRAW,0,0,10,10,gResponseFindPanel,(HMENU)(INT_PTR)id,gInstance,nullptr);applyFont(button);return button;};
    gResponseFindPrev=findButton(L"上一个",IDC_RESPONSE_FIND_PREV);gResponseFindNext=findButton(L"下一个",IDC_RESPONSE_FIND_NEXT);gResponseFindClose=findButton(L"关闭",IDC_RESPONSE_FIND_CLOSE);
    for(HWND control:{gResponseFindPanel,gFindStatus})setVisible(control,false);
    auto tooltip=[&](HWND control,const wchar_t* label){TOOLINFOW tool{sizeof(tool)};tool.uFlags=TTF_IDISHWND|TTF_SUBCLASS;tool.hwnd=gWindow;tool.uId=(UINT_PTR)control;tool.lpszText=(LPWSTR)label;SendMessageW(gSaveTooltip,TTM_ADDTOOLW,0,(LPARAM)&tool);};
    tooltip(gSend,L"发送请求 (Ctrl+Enter)");tooltip(gUrl,L"请求地址 (Ctrl+L)");tooltip(gResponseFind,L"查找响应 (Ctrl+F)，Enter 下一个，Shift+Enter 上一个，Esc 关闭");
    tooltip(gEnvironment,L"切换请求所用的 API Host");tooltip(gEnvironmentMenu,L"管理环境");
    tooltip(gMethod,L"选择 HTTP 请求方法");tooltip(gSaveMore,L"更多保存选项");tooltip(gCancel,L"取消当前请求");
    tooltip(gResponseMode,L"响应显示方式：格式化 / 原始");
    tooltip(gSummary,L"");
    tooltip(gResponseFindPrev,L"上一个 (Shift+Enter)");tooltip(gResponseFindNext,L"下一个 (Enter)");tooltip(gResponseFindClose,L"关闭查找 (Esc)");tooltip(gFindStatus,L"当前匹配 / 全部匹配；↻ 表示已循环查找");
    tooltip(gAddFolder,L"新建接口或目录");
    gEmptyTitle=child(L"STATIC",L"还没有打开接口",SS_CENTER,IDC_EMPTY_TITLE);applyFont(gEmptyTitle,gTitleFont);
    gEmptyHelp=child(L"STATIC",L"从左侧选择接口，或创建一个新接口开始。",SS_CENTER,IDC_EMPTY_HELP);
    gEmptyNewRequest=child(L"BUTTON",L"新建接口",BS_OWNERDRAW,IDC_EMPTY_NEW_REQUEST);
}

int editorPanelHeight(int height) {
    int preferred=gData.requestPanelHeight;
    if(!gData.requestPanelHeightManual&&gEditorPage==0&&ListView_GetItemCount(gKvList)<=1)
        preferred=180;
    return std::clamp(preferred,180,std::max(200,height-350));
}
void layout(int width,int height,int previousPanelHeight) {
    width=dip(width);height=dip(height);
    const bool panelDrag=previousPanelHeight>=0;
    bool moveGroup=!panelDrag;
    static int previousWidth=-1;
    bool windowWidthShrank=previousWidth>=0&&width<previousWidth;
    previousWidth=width;
    RECT oldTreeBounds{};
    if(gResizeSidebar&&gTree){GetWindowRect(gTree,&oldTreeBounds);MapWindowPoints(nullptr,gWindow,(POINT*)&oldTreeBounds,2);}
    bool freezeLists=gResizeSidebar&&gKvList;
    if(freezeLists){
        SendMessageW(gKvList,WM_SETREDRAW,FALSE,0);
        SendMessageW(gResponseHeaders,WM_SETREDRAW,FALSE,0);
    }
    // Moving each child with MoveWindow(..., TRUE) makes every control erase and
    // repaint independently.  While a splitter is being dragged that exposes
    // intermediate child surfaces (most noticeably the tree view) as trails.
    // Commit the whole layout as one window-position batch instead.
    HDWP deferred=BeginDeferWindowPos(32);
    auto move=[&](HWND control,int x,int y,int w,int h){
        if(!moveGroup)return;
        UINT flags=SWP_NOZORDER|SWP_NOACTIVATE;
        // A moving response surface must paint at its new origin. The request
        // editors only change height, so their already visible rows can stay.
        if(control==gTree||(panelDrag&&control!=gKvList&&control!=gBody))flags|=SWP_NOCOPYBITS;
        // Round a shared edge only once so joined controls meet at fractional DPI.
        const int left=px(x);
        const bool joined=control==gSave||control==gEnvironment||control==gMethod;
        const int widthPx=joined?px(x+w)-left:px(w);
        if(deferred)deferred=DeferWindowPos(deferred,control,nullptr,left,px(y),widthPx,px(h),flags);
    };
    int sidebar=std::clamp(gData.sidebarWidth,180,std::max(180,std::min(420,width-660)));int workspaceX=sidebar;int workspaceW=width-workspaceX;
    int contentX=workspaceX+CONTENT_INSET;int contentW=workspaceW-CONTENT_INSET*2;
    move(gSearchFrame,12,12,sidebar-64,32);move(gSearch,16,16,sidebar-72,24);move(gAddFolder,sidebar-44,12,32,32);move(gSidebarDivider,0,55,sidebar,1);move(gTree,8,64,sidebar-16,height-72);
    move(gSearchEmpty,8,92,sidebar-16,24);move(gClearSearch,(sidebar-88)/2,122,88,30);
    constexpr int requestRowTop=REQUEST_BAR_TOP;constexpr int rowHeight=REQUEST_BAR_HEIGHT;constexpr int saveWidth=88;constexpr int saveMoreWidth=24;constexpr int sendWidth=96;
    // Workspace actions stay fixed while request tabs scroll inside their own viewport.
    constexpr int environmentWidth=120,manageWidth=32;
    int tabViewportWidth=contentW-environmentWidth-manageWidth-4;
    gRequestTabViewportX=px(contentX);gRequestTabViewportWidth=px(tabViewportWidth);
    gRequestTabContentWidth=std::max(gRequestTabContentWidth,gRequestTabViewportWidth);
    move(gRequestTabs,contentX-dip(gTabClipStart),0,dip(gRequestTabContentWidth),REQUEST_TAB_HEIGHT);
    int saveMoreX=contentX+contentW-saveMoreWidth;int saveX=saveMoreX-saveWidth;int sendX=saveX-COMMAND_GAP-sendWidth;int urlX=contentX+106;int urlWidth=sendX-COMMAND_GAP-urlX;
    move(gMethod,contentX,requestRowTop,106,260);move(gUrlFrame,urlX,requestRowTop,urlWidth,rowHeight);auto host=textOf(gUrlHost);HDC dc=GetDC(gUrlHost);auto old=SelectObject(dc,gUiFont);SIZE extent{};
    GetTextExtentPoint32W(dc,host.c_str(),static_cast<int>(host.size()),&extent);
    SelectObject(dc,old);ReleaseDC(gUrlHost,dc);
    int hostWidth=std::min(dip(extent.cx)+18,urlWidth/2);
    move(gUrlHost,urlX+4,requestRowTop+4,hostWidth,rowHeight-8);
    move(gUrl,urlX+hostWidth+10,requestRowTop+6,urlWidth-hostWidth-18,rowHeight-12);
    move(gSend,sendX,requestRowTop,sendWidth,rowHeight);move(gCancel,sendX,requestRowTop,sendWidth,rowHeight);
    int editorTop=REQUEST_EDITOR_TOP;int editorHeight=editorPanelHeight(height);move(gEditorTabs,contentX,editorTop,TabCtrl_GetItemCount(gEditorTabs)*SECTION_TAB_WIDTH+8,36);
    move(gEnvironment,contentX+contentW-environmentWidth-manageWidth,TAB_ACTION_TOP,environmentWidth,TAB_ACTION_HEIGHT);
    move(gEnvironmentMenu,contentX+contentW-manageWidth,TAB_ACTION_TOP,manageWidth,TAB_ACTION_HEIGHT);
    move(gSave,saveX,requestRowTop,saveWidth,rowHeight);move(gSaveMore,saveMoreX,requestRowTop,saveMoreWidth,rowHeight);
    const int bodyToolbarTop=editorTop+39;
    // A native drop-down list uses its font-defined closed height and ignores
    // the requested 30-DIP height. Center that shorter control in the same
    // toolbar row as the two 30-DIP buttons instead of top-aligning it.
    move(gBodyType,contentX,bodyToolbarTop+3,180,30);move(gFormat,contentX+190,bodyToolbarTop,74,30);move(gCompress,contentX+270,bodyToolbarTop,74,30);
    bool hasValidation=GetWindowTextLengthW(gValidation)>0;int validationReserve=hasValidation?30:4;
    bool bodyEntryList=gEditorPage==2;int entryListTop=bodyEntryList?editorTop+72:editorTop+38;int entryListHeight=editorTop+editorHeight-entryListTop-validationReserve;
    moveGroup=true;
    move(gKvList,contentX,entryListTop,contentW,entryListHeight);
    move(gBody,contentX,editorTop+72,contentW,editorHeight-72-validationReserve);move(gBodyNone,contentX,editorTop+editorHeight/2,contentW,28);
    move(gValidation,contentX,editorTop+editorHeight-26,contentW,24);
    int responseTop=editorTop+editorHeight;
    // Keep the view selector anchored to the tabs, independent of search state.
    int responseTabsWidth=TabCtrl_GetItemCount(gResponseTabs)*SECTION_TAB_WIDTH+8;
    int responseModeX=contentX+responseTabsWidth+12;
    constexpr int durationWidth=220;
    int findWidth=std::min(370,std::max(1,contentX+contentW-responseModeX-40-12-durationWidth-12));
    bool findOpen=gResponseFindVisible&&gResponsePage==0;
    int summaryRight=contentX+contentW-(findOpen?findWidth+12:40);
    move(gSummary,summaryRight-durationWidth,responseTop+6,durationWidth,28);
    move(gResponseTabs,contentX,responseTop+4,responseTabsWidth,33);
    move(gResponseModeDivider,contentX+responseTabsWidth,responseTop+6,12,28);
    move(gResponseMode,responseModeX,responseTop+6,40,28);move(gResponseFind,contentX+contentW-28,responseTop+6,28,28);
    int responseBodyTop=responseTop+38;
    move(gResponseBody,contentX,responseBodyTop,contentW,std::max(40,height-responseBodyTop-10));
    move(gResponseHeaders,contentX,responseBodyTop,contentW,std::max(40,height-responseBodyTop-10));
    move(gResponseFindPanel,contentX+contentW-findWidth,responseTop+5,findWidth,32);
    moveGroup=!panelDrag;
    move(gEmptyTitle,workspaceX+(workspaceW-360)/2,height/2-72,360,34);
    move(gEmptyHelp,workspaceX+(workspaceW-500)/2,height/2-30,500,28);
    move(gEmptyNewRequest,workspaceX+(workspaceW-136)/2,height/2+20,136,40);
    if(deferred)EndDeferWindowPos(deferred);
    if(panelDrag){
        updateCodeEditorInsets(gBody);updateCodeEditorInsets(gResponseBody);
        // Flush the swept toolbar/border strip together with pending child
        // paints before the next mouse move can advance the divider again.
        int oldTop=editorTop+previousPanelHeight;
        RECT swept{px(contentX),px(std::min(oldTop,responseTop)-validationReserve),
                   px(contentX+contentW),px(std::max(oldTop,responseTop)+38)};
        RedrawWindow(gWindow,&swept,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_FRAME|RDW_ALLCHILDREN|RDW_UPDATENOW);
        return;
    }
    // Apply the narrower clip before the deferred tab measurements run, so a
    // resize cannot briefly paint or hit-test tabs over the fixed save action.
    positionRequestTabs();
    if(windowWidthShrank&&gSave)RedrawWindow(gSave,nullptr,nullptr,RDW_INVALIDATE|RDW_NOERASE|RDW_UPDATENOW);
    layoutResponseFindControls();if(!gResizeSidebar)updateSearchFormatting();updateUrlFormatting();updateCodeEditorInsets(gBody);updateCodeEditorInsets(gResponseBody);
    PostMessageW(gWindow,WM_UPDATE_TAB_OVERFLOW,0,0);
    if(gResizeSidebar){
        // Repaint the parent surface exposed by all right-side children moving.
        // WS_CLIPCHILDREN keeps this operation off the controls themselves, so
        // it clears stale background pixels without making their contents flash.
        RECT client{};GetClientRect(gWindow,&client);
        int oldWorkspaceLeft=oldTreeBounds.right+px(8);
        RECT workspaceDirty{std::min(oldWorkspaceLeft,px(workspaceX)),0,client.right,client.bottom};
        RedrawWindow(gWindow,&workspaceDirty,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_NOCHILDREN|RDW_UPDATENOW);
        // Let the edit control coalesce multiple mouse moves into one paint and
        // preserve its already-painted background while refreshing the text.
        RedrawWindow(gUrl,nullptr,nullptr,RDW_INVALIDATE|RDW_NOERASE);
        RedrawWindow(gUrlFrame,nullptr,nullptr,RDW_INVALIDATE|RDW_NOERASE);
    }
    resizeEntryColumns(gKvList,true);resizeEntryColumns(gResponseHeaders,false);
    if(freezeLists){
        SendMessageW(gKvList,WM_SETREDRAW,TRUE,0);
        SendMessageW(gResponseHeaders,WM_SETREDRAW,TRUE,0);
        RedrawWindow(gKvList,nullptr,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_FRAME|RDW_UPDATENOW);
        RedrawWindow(gResponseHeaders,nullptr,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_FRAME|RDW_UPDATENOW);
    }
    if(gResizeSidebar){
        // A TreeView owns its vertical scrollbar as non-client pixels. During
        // live resizing the common control otherwise redraws only the newly
        // exposed client strip, so old scrollbar/thumb pixels can be retained.
        // First erase the area uncovered in the parent, then repaint both the
        // complete tree client and its non-client scrollbar in the same frame.
        RECT newTreeBounds{};GetWindowRect(gTree,&newTreeBounds);MapWindowPoints(nullptr,gWindow,(POINT*)&newTreeBounds,2);
        RECT dirty{};UnionRect(&dirty,&oldTreeBounds,&newTreeBounds);
        RedrawWindow(gWindow,&dirty,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_UPDATENOW);
        RedrawWindow(gTree,nullptr,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_FRAME|RDW_UPDATENOW);
    }
}

void setWorkspaceSaveEnabled(bool ready) {
    // WM_ENABLE can paint Save synchronously. Its right edge depends on the dropdown's visibility.
    setVisible(gSaveMore,ready);
    EnableWindow(gSaveMore,ready);
    EnableWindow(gSave,ready);
}

void applyWorkspace(WorkspaceRead read) {
    if (!read.restoreFailed) gWorkspaceLoad=read.state;
    const bool ready=workspaceReady();
    if (ready) {
        gData=std::move(read.data);
        gSavedContent=std::move(read.baseline);
    }
    gEnvironmentsReady=ready && read.environmentsReady;
    setWorkspaceSaveEnabled(ready);
    EnableWindow(gEnvironment,gEnvironmentsReady);EnableWindow(gEnvironmentMenu,gEnvironmentsReady);
    EnableWindow(gAddFolder,ready);EnableWindow(gTree,ready);EnableWindow(gSearch,ready);
    setText(gEmptyTitle,ready?L"还没有打开接口":L"工作区未载入");
    setText(gEmptyNewRequest,ready?L"新建接口":L"重新读取");
    if(!ready){
        if(gWorkspaceLoad==WorkspaceLoad::DatabaseMissing){
            setText(gEmptyHelp,L"找不到工作区数据库，已保留备份。请检查文件位置或从备份恢复。");
            setText(gEmptyNewRequest,L"重试或恢复");
        }else if(gWorkspaceLoad==WorkspaceLoad::Unsupported){
            setText(gEmptyHelp,L"此版本不支持当前数据库格式，请使用兼容版本打开。原文件未修改。");
        }else if(gWorkspaceLoad==WorkspaceLoad::Corrupt){
            setText(gEmptyHelp,L"工作区文件损坏，已保留原件和副本。可重试读取或从备份恢复。");
            setText(gEmptyNewRequest,L"重试或恢复");
        }else if(gWorkspaceLoad==WorkspaceLoad::CorruptUnbacked){
            setText(gEmptyHelp,L"文件损坏且无法创建副本。原文件未修改，请检查磁盘和目录权限。");
        }else setText(gEmptyHelp,L"原文件未修改。请检查文件占用和读取权限后重试。");
    }else{
        setText(gEmptyHelp,L"从左侧选择接口，或创建一个新接口开始。");
        if(!gEnvironmentsReady)
            MessageBoxW(gWindow,L"环境配置读取或迁移失败，请检查配置文件及目录权限。",L"环境管理",MB_OK|MB_ICONWARNING);
        refreshEnvironmentButton();
    }
    if (read.restoreFailed)
        setText(gEmptyHelp,L"没有可用备份，或文件已变化。未覆盖原文件，请重新读取。");
    rebuildTree();
    for(auto& folder:gData.folders)if(auto request=firstRequestIn(*folder)){openRequest(request);break;}
    if(!selectedTab()){refreshRequestTabs();loadEditor();}
    RECT client{};GetClientRect(gWindow,&client);layout(client.right,client.bottom);
    EnableWindow(gEmptyNewRequest,TRUE);
}

void loadWorkspace(bool restore=false) {
    // Only startup and the protected empty state can start a session read.
    // The worker owns a separate model until all its baselines are ready.
    if (gWorkspaceRead.running() || workspaceReady()) return;
    setWorkspaceSaveEnabled(false);
    for (HWND control : {gEnvironment,gEnvironmentMenu,gAddFolder,gTree,gSearch,gEmptyNewRequest})
        EnableWindow(control,FALSE);
    setText(gEmptyTitle,restore?L"正在恢复工作区…":L"正在读取工作区…");
    setText(gEmptyHelp,L"");
    loadEditor();
    setVisible(gEmptyNewRequest,false);
    const auto read=[restore, recover=gServices.restoreBackup, load=gServices.loadData,
                     environments=gServices.loadEnvironments](WorkspaceRead& result) {
        if (restore) {
            result.restoreFailed=true;
            if (!recover()) return;
            result.restoreFailed=false;
        }
        const auto state=load(result.data);
        if (workspaceReady(state)) {
            result.environmentsReady=environments(result.data);
            normalizeWorkspaceUrlQueries(result.data);
            result.baseline=WorkspaceContent::from(result.data);
        }
        result.state=state;
    };
    if (!gWorkspaceRead.start(read)) applyWorkspace({});
}

void retryWorkspace() {
    if (gWorkspaceRead.running() || workspaceReady()) return;
    if(gWorkspaceLoad==WorkspaceLoad::Corrupt||gWorkspaceLoad==WorkspaceLoad::DatabaseMissing){
        TASKDIALOG_BUTTON buttons[]={{IDRETRY,L"重新读取"},{IDYES,L"从备份恢复"},{IDCANCEL,L"取消"}};
        TASKDIALOGCONFIG config{};config.cbSize=sizeof(config);config.hwndParent=gWindow;
        config.pszWindowTitle=L"恢复工作区";config.pszMainInstruction=L"如何打开工作区？";
        config.pszContent=gWorkspaceLoad==WorkspaceLoad::DatabaseMissing
            ? L"重新读取会检查数据库是否已找回。恢复会使用最近一份可用备份，备份之后的修改可能无法找回。"
            : L"重新读取会检查原文件是否已修复。恢复会用最近一份可用备份替换损坏文件，保留原文件的副本。";
        config.dwFlags=TDF_ALLOW_DIALOG_CANCELLATION|TDF_POSITION_RELATIVE_TO_WINDOW;
        config.cButtons=3;config.pButtons=buttons;config.nDefaultButton=IDRETRY;
        int choice=IDCANCEL;
        if(FAILED(gServices.showTaskDialog(&config,&choice,nullptr,nullptr))||choice==IDCANCEL)return;
        if(choice==IDYES){loadWorkspace(true);return;}
    }
    loadWorkspace();
}

void finishWindowRead() {
    if (gWorkspaceRead.ready()) applyWorkspace(gWorkspaceRead.take());
    else if (gResponseRead.ready()) finishResponseRead();
}

LRESULT CALLBACK windowProc(HWND h,UINT message,WPARAM w,LPARAM l) {
    switch(message) {
    case WM_CREATE: {
        gWindow=h;INITCOMMONCONTROLSEX controls{sizeof(controls),ICC_TREEVIEW_CLASSES|ICC_TAB_CLASSES|ICC_LISTVIEW_CLASSES};InitCommonControlsEx(&controls);
        gRichEditModule=LoadLibraryW(L"Msftedit.dll");
        gDpi=uiDpi::forWindow(h);recreateFonts();
        gSidebarBrush=CreateSolidBrush(COLOR_SIDEBAR);gWhiteBrush=CreateSolidBrush(COLOR_WHITE);gAccentBrush=CreateSolidBrush(COLOR_ACCENT);gSelectedBrush=CreateSolidBrush(COLOR_SELECTED);gHoverBrush=CreateSolidBrush(COLOR_HOVER);gBorderBrush=CreateSolidBrush(COLOR_BORDER);createControls();
        TreeView_SetBkColor(gTree,COLOR_SIDEBAR);TreeView_SetTextColor(gTree,COLOR_PRIMARY);TreeView_SetLineColor(gTree,COLOR_BORDER);TreeView_SetItemHeight(gTree,px(TREE_ROW_HEIGHT));
        ListView_SetBkColor(gKvList,COLOR_WHITE);ListView_SetTextColor(gKvList,COLOR_PRIMARY);ListView_SetTextBkColor(gKvList,CLR_NONE);
        ListView_SetBkColor(gResponseHeaders,COLOR_WHITE);ListView_SetTextColor(gResponseHeaders,COLOR_PRIMARY);ListView_SetTextBkColor(gResponseHeaders,CLR_NONE);
        loadWorkspace();return 0;
    }
    case WM_SIZE:if(w!=SIZE_MINIMIZED&&LOWORD(l)>0&&HIWORD(l)>0)layout(LOWORD(l),HIWORD(l));return 0;
    case WM_GETMINMAXINFO:{auto info=(MINMAXINFO*)l;info->ptMinTrackSize.x=px(980);info->ptMinTrackSize.y=px(640);return 0;}
    case WM_DPICHANGED:{
        commitCellEditor();gEntryHotRow=gEntryHotColumn=-1;
        gDpi=HIWORD(w);recreateFonts();for(HWND control=GetWindow(h,GW_CHILD);control;control=GetWindow(control,GW_HWNDNEXT))applyFont(control);applyFont(gUrl,gCodeFont);applyFont(gBody,gCodeFont);applyFont(gResponseBody,gCodeFont);if(gCachedEditor)applyFont(gCachedEditor,gCodeFont);applyFont(gEmptyTitle,gTitleFont);for(HWND control:{gResponseFindEdit,gResponseFindPrev,gResponseFindNext,gResponseFindClose,gFindStatus})applyFont(control);updateSearchFormatting();TreeView_SetItemHeight(gTree,px(TREE_ROW_HEIGHT));
        updateEntryMetrics();SendMessageW(gBodyType,CB_SETITEMHEIGHT,(WPARAM)-1,px(BODY_TYPE_HEIGHT));SendMessageW(gBodyType,CB_SETITEMHEIGHT,0,px(COMBO_ROW_HEIGHT));
        sizeMethodDropdown();
        SendMessageW(gRequestTabs,TCM_SETITEMSIZE,0,MAKELPARAM(0,px(REQUEST_TAB_HEIGHT-4)));
        SendMessageW(gRequestTabs,TCM_SETPADDING,0,MAKELPARAM(px(REQUEST_TAB_HORIZONTAL_PADDING),px(4)));
        refreshRequestTabs();

        SendMessageW(gEditorTabs,TCM_SETITEMSIZE,0,MAKELPARAM(px(SECTION_TAB_WIDTH),px(SECTION_TAB_HEIGHT)));
        SendMessageW(gResponseTabs,TCM_SETITEMSIZE,0,MAKELPARAM(px(SECTION_TAB_WIDTH),px(SECTION_TAB_HEIGHT)));
        auto suggested=(RECT*)l;SetWindowPos(h,nullptr,suggested->left,suggested->top,suggested->right-suggested->left,suggested->bottom-suggested->top,SWP_NOZORDER|SWP_NOACTIVATE);return 0;
    }
    case WM_ERASEBKGND:{RECT client{};GetClientRect(h,&client);FillRect((HDC)w,&client,gWhiteBrush);RECT sidebar=client;sidebar.right=px(std::clamp(gData.sidebarWidth,180,420));FillRect((HDC)w,&sidebar,gSidebarBrush);return 1;}
    case WM_CTLCOLOREDIT:
        if(gCellEditor&&((HWND)l==gCellEditor||IsChild(gCellEditor,(HWND)l))){
            HDC dc=(HDC)w;COLORREF color=gEditColumn==4?COLOR_SECONDARY:(gEditColumn==3?COLOR_TYPE_TEXT:COLOR_PRIMARY);
            if(gEditRow>=0&&!ListView_GetCheckState(gKvList,gEditRow))color=COLOR_ROW_DISABLED;
            SetTextColor(dc,color);SetBkColor(dc,COLOR_ENTRY_EDIT);SetDCBrushColor(dc,COLOR_ENTRY_EDIT);return (LRESULT)GetStockObject(DC_BRUSH);
        }
        if((HWND)l==gResponseFindEdit||(HWND)l==gSearch||(HWND)l==gBody){SetTextColor((HDC)w,COLOR_PRIMARY);SetBkColor((HDC)w,COLOR_WHITE);return (LRESULT)gWhiteBrush;}break;
    case WM_CTLCOLORSTATIC:{HDC dc=(HDC)w;SetBkMode(dc,TRANSPARENT);if((HWND)l==gSidebarDivider){SetBkColor(dc,COLOR_BORDER);return (LRESULT)gBorderBrush;}if((HWND)l==gValidation)SetTextColor(dc,COLOR_VALIDATION);
        else if((HWND)l==gFindStatus)SetTextColor(dc,!gResponseFindQuery.empty()&&gResponseSearch.matches().empty()?COLOR_ERROR_TEXT:(gResponseFindWrapped?COLOR_ACCENT:COLOR_SECONDARY));
        else if((HWND)l==gBodyNone||(HWND)l==gEmptyHelp)SetTextColor(dc,COLOR_SECONDARY);
        else SetTextColor(dc,COLOR_PRIMARY);return (LRESULT)gWhiteBrush;}
    case WM_MEASUREITEM:{
        auto item=reinterpret_cast<MEASUREITEMSTRUCT*>(l);
        if(item->CtlType==ODT_LISTBOX&&gToolbarList){item->itemHeight=px(MENU_ROW_HEIGHT);return TRUE;}
        break;
    }
    case WM_DRAWITEM:if(((DRAWITEMSTRUCT*)l)->CtlType==ODT_LISTBOX&&((DRAWITEMSTRUCT*)l)->hwndItem==gToolbarList){drawBufferedItem(*(DRAWITEMSTRUCT*)l,drawToolbarMenuRow);return TRUE;}
        if(((DRAWITEMSTRUCT*)l)->CtlType==ODT_LISTBOX&&((DRAWITEMSTRUCT*)l)->hwndItem==gOverflowList){drawOverflowRow(*(DRAWITEMSTRUCT*)l);return TRUE;}drawButton((DRAWITEMSTRUCT*)l);return TRUE;
    case WM_COMMAND: {
        int id=LOWORD(w),notification=HIWORD(w);
        if (!workspaceReady() && id!=IDC_EMPTY_NEW_REQUEST) return 0;
        if(id==IDC_RESPONSE_FIND_EDIT&&notification==EN_CHANGE&&!gLoadingEditor){
            if(gImeComposing)return 0;
            responseQueryChanged();return 0;
        }
        if(id==IDC_SEARCH&&notification==EN_CHANGE){scheduleSidebarSearch();return 0;}
        if(id==IDC_URL&&notification==EN_CHANGE&&!gLoadingEditor){
            if(auto tab=selectedTab()){
                auto& request=tab->caseSnapshot?*tab->caseSnapshot:*tab->request;
                auto input=textOf(gUrl);
                if(!gData.activeEnvironment.empty()){
                    auto originEnd=request.url.find("://");
                    bool pastedAbsolute=input.find(L"://")!=wstring::npos&&input.find(L"://")==input.find_first_of(L":/?#");
                    if(!pastedAbsolute&&originEnd!=string::npos&&originEnd==request.url.find_first_of(":/?#")){
                        auto origin=request.url.substr(0,request.url.find_first_of("/?#",originEnd+3));
                        // Clearing the visible path must not erase the hidden original host.
                        input=toWide(origin)+(input.empty()||input.front()==L'/'?L"":L"/")+input;
                    }
                    acceptEditedUrl(input,request);
                    if(pastedAbsolute)showEffectiveRequestUrl(request);
                }else acceptEditedUrl(input,request);
                // Only the URL and query table changed. Leave the body editor alone.
                scheduleSave();
            }
        }
        if(id==IDC_BODY&&notification==EN_CHANGE&&!gLoadingEditor&&!gStylingBody){
            auto tab = selectedTab();
            if (!tab || gBodyOwner.lock() != tab) return 0;
            tab->bodyPending=true;
            scheduleJsonRecheck();
            scheduleSave();
            if(!gBodyImeComposing)SetTimer(gWindow,BODY_STYLE_TIMER,160,nullptr);
        }
        switch(id) {
        case IDC_RESPONSE_MODE:{
            auto tab=selectedTab();if(!tab)break;HMENU menu=CreatePopupMenu();
            AppendMenuW(menu,MF_STRING|(!tab->rawView?MF_CHECKED:0),1,L"格式化");AppendMenuW(menu,MF_STRING|(tab->rawView?MF_CHECKED:0),2,L"原始");
            RECT rect{};GetWindowRect(gResponseMode,&rect);int choice=TrackPopupMenu(menu,TPM_RETURNCMD,rect.left,rect.bottom,0,h,nullptr);DestroyMenu(menu);
            if(choice&&tab->rawView!=(choice==2)){captureView();tab->rawView=choice==2;tab->selectionStart=tab->selectionEnd=0;tab->firstVisibleLine=tab->horizontalScroll=0;tab->responseScroll={};tab->findPosition=gResponseFindPosition=wstring::npos;showResponsePage();captureView();}break;
        }
        case IDC_RESPONSE_FIND:showResponseFind(!gResponseFindVisible);break;
        case IDC_RESPONSE_FIND_PREV:if(notification==BN_CLICKED)findInResponseBody(false);break;
        case IDC_RESPONSE_FIND_NEXT:if(notification==BN_CLICKED)findInResponseBody(true);break;
        case IDC_RESPONSE_FIND_CLOSE:if(notification==BN_CLICKED)showResponseFind(false);break;
        case IDC_ADD_FOLDER:if(notification==BN_CLICKED)showCreateMenu();break;
        case IDC_EMPTY_NEW_REQUEST:
            if(notification==BN_CLICKED){if(workspaceReady())addRequest(gSelectedFolder);else retryWorkspace();}
            break;
        case IDC_URL_HOST:if(notification==BN_CLICKED)showEnvironmentMenu(true);break;
        case IDC_ENVIRONMENT:if(notification==BN_CLICKED)showEnvironmentMenu();break;
        case IDC_ENVIRONMENT_MENU:if(notification==BN_CLICKED)openEnvironmentPage(false);break;
        case IDC_SAVE:if(notification==BN_CLICKED)saveNow(true,true);break;
        case IDC_METHOD:if(notification==CBN_SELCHANGE&&!gLoadingEditor)selectRequestMethod(selectedComboText(gMethod).c_str());break;
        case IDC_SEND:sendCurrent();break;case IDC_CANCEL:cancelCurrent();break;
        case IDC_BODY_TYPE:if(notification==CBN_SELCHANGE&&!gLoadingEditor){saveEditor(false);auto tab=selectedTab();if(tab){auto& request=tab->caseSnapshot?*tab->caseSnapshot:*tab->request;int selected=(int)SendMessageW(gBodyType,CB_GETCURSEL,0,0);const char* types[]={"None","JSON","Form URL Encoded","Multipart Form Data","Raw"};if(selected>=0&&selected<5)request.bodyType=types[selected];}scheduleJsonRecheck();updateBodyAppearance();showEditorPage();scheduleSave();}break;
        case IDC_FORMAT:if(notification==BN_CLICKED)formatCurrentJson(false);break;
        case IDC_COMPRESS:if(notification==BN_CLICKED)formatCurrentJson(true);break;
        case IDC_CLEAR_SEARCH:setText(gSearch,L"");refreshSidebar();SetFocus(gSearch);break;
        case IDC_TAB_OVERFLOW:if(notification==BN_CLICKED)showTabOverflow();break;
        case IDC_SAVE_MORE:{
            if(notification!=BN_CLICKED)break;
            auto tab=selectedTab();
            std::vector<ToolbarMenuRow> rows{{IDM_SAVE_CASE,L"另存为用例",{},false,tab&&!tab->requestCase},
                                             {IDM_SAVE_ALL,L"保存全部  Ctrl+Shift+S",{}}};
            showToolbarMenu(gSaveMore,std::move(rows),[](const ToolbarMenuRow& row){
                SendMessageW(gWindow, WM_COMMAND, row.command, 0);
            });
            break;
        }
        case IDM_SAVE_CASE:saveCurrentAsCase();break;
        case IDM_SAVE_ALL:saveAll(true);break;
        case IDM_FOLDER_ADD_REQUEST:if(gTreeSelection&&gTreeSelection->kind==NodeRef::Kind::Folder)addRequest((ApiFolder*)gTreeSelection->value);break;
        case IDM_FOLDER_ADD_CHILD:if(gTreeSelection&&gTreeSelection->kind==NodeRef::Kind::Folder)addFolder((ApiFolder*)gTreeSelection->value);break;
        case IDM_CANCEL_IMPORT:
            if(gImporting){
                gImportCancel=true;
                if(auto handle=gImportRequest.exchange(nullptr))WinHttpCloseHandle(handle);
                InvalidateRect(gTree,nullptr,FALSE);
            }
            break;
        case IDM_FOLDER_IMPORT:if(gTreeSelection&&gTreeSelection->kind==NodeRef::Kind::Folder)importOpenApi((ApiFolder*)gTreeSelection->value);break;
        case IDM_FOLDER_RENAME:if(gTreeSelection&&gTreeSelection->kind==NodeRef::Kind::Folder)renameSelection();break;
        case IDM_REQUEST_RENAME:renameSelection();break;
        case IDM_FOLDER_DELETE:if(gTreeSelection&&gTreeSelection->kind==NodeRef::Kind::Folder)deleteFolder((ApiFolder*)gTreeSelection->value);break;
        case IDM_REQUEST_OPEN:
            if (gTreeSelection && gTreeSelection->kind == NodeRef::Kind::Request) openRequest(gTreeSelection->ownerRequest);
            else if (gTreeSelection && gTreeSelection->kind == NodeRef::Kind::Case)
                openRequest(gTreeSelection->ownerRequest, static_cast<ApiRequestCase*>(gTreeSelection->value));
            break;
        case IDM_REQUEST_DUPLICATE:
        case IDM_REQUEST_MOVE:
        case IDM_REQUEST_DELETE:
            if (!gTreeSelection || gTreeSelection->kind != NodeRef::Kind::Request) break;
            if (id == IDM_REQUEST_DUPLICATE) duplicateRequest(gTreeSelection->ownerRequest);
            else if (id == IDM_REQUEST_MOVE) moveRequest(gTreeSelection->ownerRequest);
            else deleteRequest(gTreeSelection->ownerRequest);
            break;
        case IDM_CASE_DELETE:
            if (gTreeSelection && gTreeSelection->kind == NodeRef::Kind::Case)
                deleteCase(gTreeSelection->ownerRequest, static_cast<ApiRequestCase*>(gTreeSelection->value));
            break;
        }return 0;
    }

    case WM_NOTIFY: {
        auto header=(LPNMHDR)l;
        if(header->idFrom==IDC_TREE&&header->code==NM_CUSTOMDRAW)return drawTreeItem((NMTVCUSTOMDRAW*)l);
        if(header->idFrom==IDC_KV_LIST&&header->code==NM_CUSTOMDRAW)return drawEntryList((NMLVCUSTOMDRAW*)l);
        if(header->idFrom==IDC_RESPONSE_HEADERS&&header->code==NM_CUSTOMDRAW)return drawResponseHeaders((NMLVCUSTOMDRAW*)l);
        if(header->idFrom==IDC_TREE&&header->code==TVN_SELCHANGEDW){auto info=(NMTREEVIEWW*)l;gTreeSelection=(NodeRef*)info->itemNew.lParam;if(gTreeSelection){gSelectedFolder=gTreeSelection->ownerFolder;if(!gSelectingTree&&!gRebuildingTree&&gTreeSelection->kind==NodeRef::Kind::Request)openRequest((ApiRequest*)gTreeSelection->value);else if(!gSelectingTree&&!gRebuildingTree&&gTreeSelection->kind==NodeRef::Kind::Case)openRequest(gTreeSelection->ownerRequest,(ApiRequestCase*)gTreeSelection->value);}return 0;}
        if(header->idFrom==IDC_TREE&&header->code==TVN_BEGINDRAGW){
            auto info=(NMTREEVIEWW*)l;auto ref=(NodeRef*)info->itemNew.lParam;
            if(ref&&ref->kind==NodeRef::Kind::Request){gDragRequest=(ApiRequest*)ref->value;gDragTarget=nullptr;gDragHover=nullptr;SetCapture(h);SetCursor(LoadCursorW(nullptr,IDC_SIZEALL));}
            return 0;
        }
        if(header->idFrom==IDC_TREE&&header->code==TVN_ITEMEXPANDEDW){
            rememberTreeExpansion(((NMTREEVIEWW*)l)->itemNew.hItem);
            return 0;
        }
        if(header->idFrom==IDC_TREE&&header->code==NM_RCLICK){POINT point{};GetCursorPos(&point);POINT local=point;ScreenToClient(gTree,&local);TVHITTESTINFO hit{};hit.pt=local;TreeView_HitTest(gTree,&hit);if(hit.hItem){TreeView_SelectItem(gTree,hit.hItem);showTreeMenu(point);}return 0;}
        if(header->idFrom==IDC_TREE&&header->code==NM_CLICK){
            POINT point{};GetCursorPos(&point);ScreenToClient(gTree,&point);TVHITTESTINFO hit{};hit.pt=point;TreeView_HitTest(gTree,&hit);
            if(hit.hItem){TVITEMW item{};item.hItem=hit.hItem;item.mask=TVIF_PARAM;TreeView_GetItem(gTree,&item);auto ref=(NodeRef*)item.lParam;
                int contentLeft=treeItemContentLeft(hit.hItem);bool onExpander=TreeView_GetChild(gTree,hit.hItem)!=nullptr&&point.x>=contentLeft-px(18)&&point.x<contentLeft;
                if(ref&&onExpander)TreeView_Expand(gTree,hit.hItem,TVE_TOGGLE);
                else if(ref&&ref->kind==NodeRef::Kind::Folder)TreeView_Expand(gTree,hit.hItem,TVE_TOGGLE);
                else if(ref&&ref->kind==NodeRef::Kind::Request)openRequest((ApiRequest*)ref->value);
                else if(ref&&ref->kind==NodeRef::Kind::Case)openRequest(ref->ownerRequest,(ApiRequestCase*)ref->value);
            }return 0;
        }
        if(header->idFrom==IDC_REQUEST_TABS&&header->code==TCN_SELCHANGE){commitCellEditor();saveEditor();captureView();for(int& row:gSelectedEntryRows)row=-1;gSelectedTab=TabCtrl_GetCurSel(gRequestTabs);loadEditor();selectTreeTab(selectedTab());PostMessageW(gWindow,WM_UPDATE_TAB_OVERFLOW,0,0);return 0;}
        // Closing is intercepted before the tab control changes selection.
        if(header->idFrom==IDC_EDITOR_TABS&&header->code==TCN_SELCHANGE){commitCellEditor();saveEditor();gEditorPage=TabCtrl_GetCurSel(gEditorTabs);if(auto tab=selectedTab())tab->editorPage=gEditorPage;showEditorPage();return 0;}
        if(header->idFrom==IDC_RESPONSE_TABS&&header->code==TCN_SELCHANGE){captureView();gResponsePage=TabCtrl_GetCurSel(gResponseTabs);if(auto tab=selectedTab())tab->responsePage=gResponsePage;showResponsePage();return 0;}
        if(header->idFrom==IDC_KV_LIST&&header->code==LVN_ITEMCHANGED){auto changed=(NMLISTVIEW*)l;if(!gLoadingEntryList){gSelectedEntryRows[gEditorPage]=-1;if(changed->iItem>=0&&listCheckboxStateChanged(changed->uOldState,changed->uNewState)){saveEditor();scheduleSave();}}return 0;}
        if(header->idFrom==IDC_KV_LIST&&header->code==NM_CLICK)return 0;
        if(header->idFrom==IDC_KV_LIST&&header->code==NM_DBLCLK){auto click=(NMITEMACTIVATE*)l;if(click->iItem>=0&&click->iSubItem>0&&click->iSubItem<5)editListCell(click->iItem,click->iSubItem);return 0;}
        return 0;
    }
    case WM_EDIT_ENTRY_CELL:{auto tab=selectedTab();string bodyType=tab?(tab->caseSnapshot?tab->caseSnapshot->bodyType:tab->request->bodyType):string();bool listPage=tab&&(gEditorPage<2||(gEditorPage==2&&(bodyType=="Form URL Encoded"||bodyType=="Multipart Form Data")));int row=(int)w,column=(int)l;if(listPage&&IsWindowVisible(gKvList)&&row>=0&&row<ListView_GetItemCount(gKvList)&&column>=1&&column<=4)editListCell(row,column);return 0;}
    case WM_MOUSEMOVE:
        if(gResizeSidebar){RECT client{};GetClientRect(h,&client);gData.sidebarWidth=std::clamp(dip((int)(short)LOWORD(l)),180,std::max(180,std::min(420,dip((int)client.right)-660)));layout((int)client.right,(int)client.bottom);SetCursor(LoadCursorW(nullptr,IDC_SIZEWE));return 0;}
        if(gResizePanels){
            RECT client{};GetClientRect(h,&client);int height=dip(client.bottom);
            int previous=editorPanelHeight(height);
            gData.requestPanelHeightManual=true;
            gData.requestPanelHeight=std::clamp(dip((short)HIWORD(l))-REQUEST_EDITOR_TOP,180,std::max(200,height-350));
            if(previous!=gData.requestPanelHeight)layout(client.right,client.bottom,previous);
            SetCursor(LoadCursorW(nullptr,IDC_SIZENS));return 0;
        }
        if(gDragRequest){
            POINT point{(short)LOWORD(l),(short)HIWORD(l)};MapWindowPoints(h,gTree,&point,1);TVHITTESTINFO hit{};hit.pt=point;TreeView_HitTest(gTree,&hit);
            gDragTarget=nullptr;if(hit.hItem){TVITEMW item{};item.mask=TVIF_PARAM;item.hItem=hit.hItem;TreeView_GetItem(gTree,&item);auto ref=(NodeRef*)item.lParam;if(ref&&ref->kind==NodeRef::Kind::Folder)gDragTarget=(ApiFolder*)ref->value;else if(ref&&ref->kind==NodeRef::Kind::Request)gDragTarget=ref->ownerFolder;}
            if(hit.hItem!=gDragHover){TreeView_SelectDropTarget(gTree,hit.hItem);gDragHover=hit.hItem;}SetCursor(LoadCursorW(nullptr,gDragTarget&&gDragTarget!=findFolderForRequest(gDragRequest)?IDC_SIZEALL:IDC_NO));return 0;
        }break;
    case WM_LBUTTONUP:
        if(gResizeSidebar||gResizePanels){RECT client{};GetClientRect(h,&client);if(gResizeSidebar)gData.sidebarWidth=std::clamp(dip((int)(short)LOWORD(l)),180,std::max(180,std::min(420,dip((int)client.right)-660)));if(gResizePanels){int editorTop=REQUEST_EDITOR_TOP;gData.requestPanelHeightManual=true;gData.requestPanelHeight=std::clamp(dip((int)(short)HIWORD(l))-editorTop,180,std::max(200,dip((int)client.bottom)-350));}gResizeSidebar=gResizePanels=false;ReleaseCapture();layout((int)client.right,(int)client.bottom);RedrawWindow(h,nullptr,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN|RDW_UPDATENOW);setSaveStatus(L"未保存");SetCursor(LoadCursorW(nullptr,IDC_ARROW));return 0;}
        if(gDragRequest){auto request=gDragRequest;auto target=gDragTarget;endTreeDrag();if(target)moveRequestDirect(request,target);return 0;}break;
    case WM_CAPTURECHANGED:
        if(gDragRequest)endTreeDrag();
        break;
    case WM_LBUTTONDOWN: {
        if (!workspaceReady()) return 0;
        POINT point{dip((short)LOWORD(l)),dip((short)HIWORD(l))};RECT client{};GetClientRect(h,&client);client.right=dip(client.right);client.bottom=dip(client.bottom);
        if(std::abs(point.x-gData.sidebarWidth)<=5){gResizeSidebar=true;SetCapture(h);SetCursor(LoadCursorW(nullptr,IDC_SIZEWE));return 0;}
        int splitterY=REQUEST_EDITOR_TOP+editorPanelHeight((int)client.bottom);
        if(point.x>gData.sidebarWidth&&std::abs(point.y-splitterY)<=5){gResizePanels=true;SetCapture(h);SetCursor(LoadCursorW(nullptr,IDC_SIZENS));return 0;}
        break;
    }
    case WM_SETCURSOR: {
        POINT point{};GetCursorPos(&point);ScreenToClient(h,&point);point.x=dip(point.x);point.y=dip(point.y);RECT client{};GetClientRect(h,&client);client.right=dip(client.right);client.bottom=dip(client.bottom);
        if(std::abs(point.x-gData.sidebarWidth)<=5){SetCursor(LoadCursorW(nullptr,IDC_SIZEWE));return TRUE;}
        int splitterY=REQUEST_EDITOR_TOP+editorPanelHeight((int)client.bottom);
        if(point.x>gData.sidebarWidth&&std::abs(point.y-splitterY)<=5){SetCursor(LoadCursorW(nullptr,IDC_SIZENS));return TRUE;}
        break;
    }
    case WM_KEYDOWN:
        if(GetKeyState(VK_CONTROL)<0&&w==VK_RETURN){sendCurrent();return 0;}if(GetKeyState(VK_CONTROL)<0&&w=='S'){saveShortcut();return 0;}
        if(GetKeyState(VK_CONTROL)<0&&w=='D'){duplicateSelectedTab();return 0;}
        if(w==VK_F2&&GetFocus()==gTree){renameSelection();return 0;}if(w==VK_DELETE&&GetFocus()==gTree&&gTreeSelection){if(gTreeSelection->kind==NodeRef::Kind::Request)deleteRequest((ApiRequest*)gTreeSelection->value);else if(gTreeSelection->kind==NodeRef::Kind::Folder)deleteFolder((ApiFolder*)gTreeSelection->value);else deleteCase(gTreeSelection->ownerRequest,(ApiRequestCase*)gTreeSelection->value);return 0;}break;
    case WM_SEARCH_CLEARED:
        if (!gSearchComposing && !gRenderedSearch.empty() && !GetWindowTextLengthW(gSearch)) refreshSidebar();
        return 0;
    case WM_UPDATE_TAB_OVERFLOW:updateTabOverflow();return 0;
    case WM_READ_DONE:finishWindowRead();return 0;
    case WM_TIMER:
        if(w==READ_CHECK_TIMER){finishWindowRead();return 0;}
        if(w==SAVE_CHECK_TIMER){if(!gClosingPrompt)finishSave(false);return 0;}
        if (w == SIDEBAR_SEARCH_TIMER) {
            KillTimer(h, SIDEBAR_SEARCH_TIMER);
            if (!gSearchComposing && (gSidebar.hasEdits() || gRenderedSearch != trimWide(textOf(gSearch))))
                refreshSidebar();
            return 0;
        }
        if(w==RESPONSE_FIND_TIMER){
            if(gFindPending && !gImeComposing){
                // Reading Rich Edit's text would synchronously append every
                // remaining batch. Let the idle loop render between messages.
                // Explicit Enter / navigation can still request the full text.
                if(!gResponseView.pendingText.empty() && SetTimer(h,RESPONSE_FIND_TIMER,25,nullptr))return 0;
                refreshResponseFind(true);
                captureView();
            }
            return 0;
        }
        if(w==JSON_RECHECK_TIMER){recheckEditedJson();return 0;}
        if(w==BODY_STYLE_TIMER){updateBodyAppearance();return 0;}
        if(w==FIND_WRAP_TIMER){KillTimer(h,FIND_WRAP_TIMER);gResponseFindWrapped=false;updateResponseFindStatus();return 0;}
        if(w==SAVE_FEEDBACK_TIMER){KillTimer(h,SAVE_FEEDBACK_TIMER);if(!gSaveFailed&&textOf(gSave)==L"已保存"){setText(gSave,L"保存");InvalidateRect(gSave,nullptr,FALSE);}return 0;}
        if(w==DIRTY_TIMER){
            KillTimer(h,DIRTY_TIMER);
            if (auto tab = selectedTab(); tab && !gBodyImeComposing) syncBodyDraft(*tab);
            updateDirtyStatus();return 0;
        }
        if(w==REQUEST_TIMER){
            reapRetiredTabs();
            bool sending=!gRetiredTabs.empty();for(const auto& tab:gTabs)if(tab->sending){
                sending=true;
                if(tab==selectedTab())InvalidateRect(gSummary,nullptr,FALSE);
            }
            if(sending)InvalidateRect(gRequestTabs,nullptr,FALSE);
            if(!sending)KillTimer(h,REQUEST_TIMER);return 0;
        }break;
    case WM_HTTP_DONE:{
        std::unique_ptr<HttpCompletion> completion((HttpCompletion*)w);auto tab=completion->tab;auto& result=completion->result;
        auto retired=std::find(gRetiredTabs.begin(),gRetiredTabs.end(),tab);
        if(retired!=gRetiredTabs.end()){
            if(tab->worker.joinable())tab->worker.join();
            gRetiredTabs.erase(retired);return 0;
        }
        // Closed/deleted requests can still finish asynchronously; their model pointers are no longer valid.
        if(std::find(gTabs.begin(),gTabs.end(),tab)==gTabs.end())return 0;
        if(gClosingPrompt){gDeferredCompletions.emplace_back(WM_HTTP_DONE,(WPARAM)completion.release());return 0;}
        // Cancellation may arrive while the worker formats the body or its result is queued.
        if(tab->cancel.load()){
            result.cancelled=true;
            result.transportSuccess=false;
        }
        if(selectedTab()==tab)captureView();
        tab->networkError.clear();tab->sending=false;InvalidateRect(gRequestTabs,nullptr,FALSE);
        if(result.transportSuccess){
            tab->responseBody = ResponseBody(std::move(result.rawBody), std::move(result.prettyBody));
            // Compare only resident editor data, never a tab's deferred reader.
            // A replay still replaces the request, headers, timing and selection.
            for(auto* view:{&gResponseView,&gCachedView})if(view->owner.lock()==tab){
                if(view->body==tab->responseBody){
                    view->body=view->source=tab->responseBody;
                }else if(view==&gCachedView)dropCachedView();
                else *view={};
            }
            tab->responseHeaders = std::move(result.headers);
            tab->statusCode=result.statusCode;tab->summary=std::to_wstring(result.statusCode)+L" "+result.statusText+L"    "+std::to_wstring(result.durationMs)+L" ms";
            if(result.truncated)tab->summary+=TRUNCATED_SUMMARY;
            // Only ordinary request tabs can save the result as a new case.
            // Existing cases need no second copy of sent headers and fields.
            if(!tab->requestCase)
                tab->responseRequest=std::make_unique<RequestSnapshot>(std::move(completion->request));
            tab->responseSummary=tab->summary;tab->oldResponse=false;
            tab->selectionStart=tab->selectionEnd=0;tab->firstVisibleLine=tab->horizontalScroll=0;tab->responseScroll={};tab->findPosition=wstring::npos;tab->findStatus.clear();
        }else{
            tab->summary=(result.cancelled?L"已取消    ":L"网络错误    ")+std::to_wstring(result.durationMs)+L" ms";
            if(!result.cancelled)tab->networkError=std::move(result.errorMessage);
            tab->oldResponse=!tab->responseSummary.empty();
        }
        if(selectedTab()==tab){
            refreshValidation(*tab);
            setVisible(gSend,true);setVisible(gCancel,false);
            if(result.transportSuccess){
                gResponseFindPosition=tab->findPosition;setText(gFindStatus,tab->findStatus);
                showResponsePage();
            }else updateResponseSummary();
        }
        // Ordinary responses and failed retries do not change persisted fields.
        // Avoid walking the entire workspace for each completed request.
        if(tab->requestCase && result.transportSuccess)updateDirtyStatus();
        return 0;
    }
    case WM_IMPORT_DONE: {
        if(!gClosingPrompt)finishSave();
        if(gClosingPrompt){gDeferredCompletions.emplace_back(WM_IMPORT_DONE,w);return 0;}
        std::unique_ptr<ImportDownload> download((ImportDownload*)w);gImporting=false;
        if(gImportWorker.joinable())gImportWorker.join();
        gImportFolderId.clear();InvalidateRect(gTree,nullptr,FALSE);
        if (gImportCancel || download->cancelled) return 0;
        if (!download->error.empty()) {
            MessageBoxW(gWindow, download->error.c_str(), L"导入 OpenAPI/Swagger 失败", MB_OK | MB_ICONWARNING);
            return 0;
        }
        ApiFolder* target = findFolderById(download->targetId);
        if (!target) {
            MessageBoxW(gWindow, L"目标目录已被删除，无法应用导入结果。", L"导入 OpenAPI/Swagger 失败", MB_OK | MB_ICONWARNING);
            return 0;
        }
        commitCellEditor();
        saveEditor();
        const auto preview = previewOpenApiImport(*target, download->plan);
        if(preview.added+preview.overwritten+preview.skipped==0){
            wstring notice=L"未找到可导入的接口。";
            if(preview.skippedOperations)
                notice+=L"\r\n无法导入："+std::to_wstring(preview.skippedOperations);
            MessageBoxW(gWindow,notice.c_str(),L"导入 OpenAPI/Swagger",MB_OK|MB_ICONINFORMATION);
            return 0;
        }
        bool overwrite=false;
        if(preview.skipped>0){
            wstring conflictMessage=L"发现 "+std::to_wstring(preview.skipped)+L" 个目录、请求方法和 URL 相同的接口。";
            TASKDIALOG_BUTTON buttons[]={{IDYES,L"覆盖已有接口"},{IDNO,L"跳过重复接口"},{IDCANCEL,L"取消导入"}};
            TASKDIALOGCONFIG config{};config.cbSize=sizeof(config);config.hwndParent=gWindow;
            config.dwFlags=TDF_ALLOW_DIALOG_CANCELLATION|TDF_POSITION_RELATIVE_TO_WINDOW;
            config.pszWindowTitle=L"导入 OpenAPI/Swagger";config.pszMainInstruction=L"如何处理重复接口？";
            config.pszContent=conflictMessage.c_str();config.pButtons=buttons;config.cButtons=3;config.nDefaultButton=IDNO;
            int choice=IDCANCEL;
            if(FAILED(gServices.showTaskDialog(&config,&choice,nullptr,nullptr))||choice==IDCANCEL)return 0;
            overwrite=choice==IDYES;
        }
        SaveSelection imported;
        const auto summary = applyOpenApiImport(*target, download->plan, overwrite, &imported.requests);
        if (!imported.requests.empty()) {
            refreshRequestTabs();
            const auto current = selectedTab();
            if (current && !current->requestCase && imported.requests.count(current->request->id)) loadEditor();
            gSidebar.mergeImport(*target, imported.requests);
            if (!saveSelection(std::move(imported), false)) return 0;
        }
        wstring result=L"导入完成。\r\n新增："+std::to_wstring(summary.added)+L"\r\n覆盖："+std::to_wstring(summary.overwritten)+L"\r\n跳过冲突："+std::to_wstring(summary.skipped)+L"\r\n无法导入："+std::to_wstring(summary.skippedOperations);
        MessageBoxW(gWindow,result.c_str(),L"导入 OpenAPI/Swagger",MB_OK|MB_ICONINFORMATION);return 0;
    }
    case WM_CLOSE:
        finishSave();
        commitCellEditor();saveEditor();
        if(workspaceDirty()||gSaveFailed){
            int choice=askSaveChanges(L"退出前处理未保存修改",L"接口、用例或目录有未保存修改。请选择保存全部、放弃修改或返回编辑。",true);
            if(choice==IDCANCEL)return 0;
            if(choice==IDYES&&!saveAll())return 0;
        }else if(workspaceReady()&&gServices.saveLayout){
            syncVisibleFolderExpansionState();
            gServices.saveLayout(gData);
        }
        gImportCancel=true;{HINTERNET handle=gImportRequest.exchange(nullptr);if(handle)WinHttpCloseHandle(handle);}if(gImportWorker.joinable())gImportWorker.join();
        for(auto& tab:gTabs)tab->cancelNow();for(auto& tab:gRetiredTabs)tab->cancelNow();
        for(auto& tab:gTabs)if(tab->worker.joinable())tab->worker.join();
        for(auto& tab:gRetiredTabs)if(tab->worker.joinable())tab->worker.join();
        {MSG pending{};while(PeekMessageW(&pending,h,WM_HTTP_DONE,WM_HTTP_DONE,PM_REMOVE))delete reinterpret_cast<HttpCompletion*>(pending.wParam);
        while(PeekMessageW(&pending,h,WM_IMPORT_DONE,WM_IMPORT_DONE,PM_REMOVE))delete reinterpret_cast<ImportDownload*>(pending.wParam);}
        gRetiredTabs.clear();
        DestroyWindow(h);return 0;
    case WM_DESTROY:
        // Session services belong to the entry point. No worker may outlive
        // them or apply an unclaimed result to a closing window.
        if (gWorkspaceRead.running()) gWorkspaceRead.take();
        if (gResponseRead.running()) gResponseRead.take();
        DeleteObject(gUiFont);DeleteObject(gCodeFont);DeleteObject(gTitleFont);DeleteObject(gTreeFolderFont);DeleteObject(gTreeMethodFont);DeleteObject(gEntryTypeFont);DeleteObject(gSidebarBrush);DeleteObject(gWhiteBrush);DeleteObject(gAccentBrush);DeleteObject(gSelectedBrush);DeleteObject(gHoverBrush);DeleteObject(gBorderBrush);PostQuitMessage(0);return 0;
    }return DefWindowProcW(h,message,w,l);
}
}

static bool nextUiMessage(MSG& message) {
    // Service paints, input and completions between batches. The pending text
    // belongs to the active view, so replacing it cancels work without a queue.
    while(gResponsePage==0 && !gResponseView.pendingText.empty()){
        if(PeekMessageW(&message,nullptr,0,0,PM_REMOVE))return message.message!=WM_QUIT;
        appendResponseChunk();
    }
    return GetMessageW(&message,nullptr,0,0)>0;
}

int runMainWindow(HINSTANCE instance,int showCommand,const MainWindowServices& services) {
    gServices=services;
    uiDpi::initialize();
    gInstance=instance;CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);gDpi=uiDpi::system();
    WNDCLASSW findPanelClass{};findPanelClass.hInstance=instance;findPanelClass.lpfnWndProc=responseFindPanelProc;findPanelClass.lpszClassName=L"FeatherApiResponseFind";findPanelClass.hCursor=LoadCursorW(nullptr,IDC_ARROW);findPanelClass.hbrBackground=(HBRUSH)(COLOR_WINDOW+1);RegisterClassW(&findPanelClass);
    WNDCLASSW wc{};wc.hInstance=instance;wc.lpfnWndProc=windowProc;wc.lpszClassName=L"FeatherApiWindow";wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);wc.hIcon=LoadIconW(instance,MAKEINTRESOURCEW(IDI_FEATHERAPI));wc.hbrBackground=(HBRUSH)(COLOR_WINDOW+1);wc.style=CS_DBLCLKS;RegisterClassW(&wc);
    HWND window=CreateWindowW(wc.lpszClassName,L"FeatherApi",WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,CW_USEDEFAULT,CW_USEDEFAULT,px(1280),px(820),nullptr,nullptr,instance,nullptr);
    ShowWindow(window,showCommand);UpdateWindow(window);MSG message{};while(nextUiMessage(message)){
        if(message.message==WM_IME_STARTCOMPOSITION)gImeComposing=true;
        if(message.message==WM_IME_ENDCOMPOSITION)gImeComposing=false;
        bool mainActive=IsWindowEnabled(gWindow)!=FALSE&&!gClosingPrompt&&!gImeComposing;
        if(mainActive&&message.message==WM_KEYDOWN){
            bool ctrl=GetKeyState(VK_CONTROL)<0,shift=GetKeyState(VK_SHIFT)<0;HWND focus=GetFocus();
            if(!ctrl&&message.wParam==VK_RETURN){wchar_t cls[32]{};GetClassNameW(focus,cls,32);if(_wcsicmp(cls,L"Button")==0){SendMessageW(focus,BM_CLICK,0,0);continue;}}
            if(ctrl&&message.wParam=='L'&&selectedTab()){commitCellEditor();SetFocus(gUrl);SendMessageW(gUrl,EM_SETSEL,0,-1);continue;}
            if(ctrl&&message.wParam=='W'){closeTab(gSelectedTab);continue;}
            if(ctrl&&message.wParam==VK_TAB){switchRequestTab(shift);continue;}
            if(ctrl&&message.wParam=='F'&&selectedTab()){
                showResponseFind(true);continue;
            }
            if(message.wParam==VK_ESCAPE&&gResponseFindVisible&&(focus==gResponseFindEdit||IsChild(gResponseFindPanel,focus)||focus==gResponseBody)){showResponseFind(false);continue;}
            if(message.wParam==VK_TAB&&!ctrl){
                if(gCellEditor||focus==gKvList)navigateEntry(shift);else moveFocus(focus,shift);continue;
            }
        }
        if(mainActive&&message.message==WM_KEYDOWN&&GetKeyState(VK_CONTROL)<0&&message.wParam==VK_RETURN){sendCurrent();continue;}
        if(mainActive&&message.message==WM_KEYDOWN&&GetKeyState(VK_CONTROL)<0&&message.wParam=='S'){saveShortcut();continue;}
        if(mainActive&&message.message==WM_KEYDOWN&&GetKeyState(VK_CONTROL)<0&&message.wParam=='D'){duplicateSelectedTab();continue;}
        if(mainActive&&message.message==WM_KEYDOWN&&message.wParam==VK_F2&&GetFocus()==gTree){renameSelection();continue;}
        if(mainActive&&message.message==WM_KEYDOWN&&message.wParam==VK_DELETE&&GetFocus()==gTree&&gTreeSelection){
            if(gTreeSelection->kind==NodeRef::Kind::Request)deleteRequest((ApiRequest*)gTreeSelection->value);
            else if(gTreeSelection->kind==NodeRef::Kind::Folder)deleteFolder((ApiFolder*)gTreeSelection->value);
            else deleteCase(gTreeSelection->ownerRequest,(ApiRequestCase*)gTreeSelection->value);
            continue;
        }
        TranslateMessage(&message);DispatchMessageW(&message);
    }if(gRichEditModule){FreeLibrary(gRichEditModule);gRichEditModule=nullptr;}CoUninitialize();return (int)message.wParam;
}
