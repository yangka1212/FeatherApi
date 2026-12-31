// Exercise the actual Win32 controllers against an isolated fixture. No user data is loaded or saved.
#include "ui/main_window.h"
#include "ui/ui_helpers.h"
#include "domain/interaction_state.h"
#include "application/openapi_import.h"
#include "application/request_operations.h"
#include "infrastructure/http_client.h"
#include "infrastructure/sqlite_workspace.h"
#include "json/json.h"
#include "platform/encoding.h"
#include "platform/identity.h"
#include "infrastructure/storage.h"
#include <commctrl.h>
#include <filesystem>
#include <fstream>
#include <iostream>

static bool testMode=false,failSave=false;
static int closeChoice=IDCANCEL,closePrompts=0,saveCalls=0,failures=0;
static std::wstring testDataPath;
WorkspaceLoad loadTestData(AppData&);
WorkspaceSave saveTestData(const AppData&);
HRESULT WINAPI testTaskDialog(const TASKDIALOGCONFIG*,int*,int*,BOOL*);

// White-box controller coverage; production dependencies use the explicit service seam.
#include "ui/main_window.cpp"

static ResponseBody testJsonResponse(const std::string& raw) {
    return ResponseBody(raw, prettyJson(raw));
}

WorkspaceLoad loadTestData(AppData& data) {
    if(!testMode&&loadAppDataFromPath(testDataPath,data))return WorkspaceLoad::Loaded;
    auto folder=std::make_unique<ApiFolder>();folder->id="folder";folder->name="交互验证（独立测试数据）";folder->expanded=true;
    auto request=std::make_unique<ApiRequest>();request->id="request";request->name="参数与响应测试";request->url="http://127.0.0.1:8765/test";
    request->query={{true,"name","中文","string","测试参数"},{true,"page","1","number","页码"}};
    auto c=std::make_unique<ApiRequestCase>();c->id="case";c->name="成功用例";c->url=request->url;
    c->responseSummary="200 OK    12 ms    50 B";c->responseBody=testJsonResponse("{\"message\":\"中文\",\"items\":[1,2,3],\"ok\":true}");
    request->cases.push_back(std::move(c));folder->requests.push_back(std::move(request));
    auto second=std::make_unique<ApiRequest>();second->id="second";second->name="JSON 校验测试";second->method="POST";second->url="http://127.0.0.1:8765/test";second->bodyType="JSON";second->body="{\"ok\":true}";
    folder->requests.push_back(std::move(second));data.folders.push_back(std::move(folder));return WorkspaceLoad::Loaded;
}
WorkspaceSave saveTestData(const AppData& data) {
    ++saveCalls;
    return !failSave&&saveAppDataToPath(data,testDataPath)?WorkspaceSave::Saved:WorkspaceSave::Failed;
}
HRESULT WINAPI testTaskDialog(const TASKDIALOGCONFIG* config,int* button,int* radio,BOOL* verified) {
    if(!testMode)return TaskDialogIndirect(config,button,radio,verified);
    ++closePrompts;*button=closeChoice;return S_OK;
}
static void check(bool condition,const char* name) {
    std::cout<<(condition?"PASS  ":"FAIL  ")<<name<<"\n";if(!condition)++failures;
}
// Dispatch the actual completion message without firing unrelated UI timers.
static void waitForReads() {
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while (gWorkspaceRead.running() || gResponseRead.running()) {
        MSG message{};
        if (PeekMessageW(&message,gWindow,WM_READ_DONE,WM_READ_DONE,PM_REMOVE))
            DispatchMessageW(&message);
        else
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (std::chrono::steady_clock::now()>deadline) {
            check(false,"background read completed before timeout");
            break;
        }
    }
}
static void checkButtonPainting() {
    const int width=px(120),height=px(36);
    HDC screen=GetDC(gWindow),dc=CreateCompatibleDC(screen);
    HBITMAP surface=CreateCompatibleBitmap(screen,width,height);
    auto previous=SelectObject(dc,surface);
    HWND oldHot=gRequestToolbarHot;
    auto render=[&](HWND button,UINT state){
        DRAWITEMSTRUCT item{};
        item.CtlType=ODT_BUTTON;
        item.CtlID=GetDlgCtrlID(button);
        item.hwndItem=button;
        item.itemState=state;
        item.rcItem={0,0,width,height};
        item.hDC=dc;
        drawButton(&item);
        return GetPixel(dc,px(12),height/2);
    };
    gRequestToolbarHot=nullptr;
    check(render(gSend,0)==RGB(37,99,235) && render(gSend,ODS_SELECTED)==RGB(29,78,216) &&
          render(gSend,ODS_DISABLED)==RGB(225,232,244),"send button keeps normal, pressed and disabled fills");
    gRequestToolbarHot=gSend;
    check(render(gSend,0)==RGB(32,87,218) && render(gSend,ODS_SELECTED)==RGB(29,78,216),
          "send button press takes precedence over hover");
    gRequestToolbarHot=gFormat;
    check(render(gFormat,0)==RGB(244,246,249) && render(gFormat,ODS_SELECTED)==RGB(235,239,245) &&
          render(gFormat,ODS_DISABLED)==RGB(250,251,253),"secondary button keeps hover, pressed and disabled fills");
    render(gEmptyNewRequest,ODS_FOCUS);
    check(GetPixel(dc,width/2,px(4))==RGB(255,255,255),"empty page action has a white inset focus ring");
    render(gEmptyNewRequest,ODS_FOCUS|ODS_NOFOCUSRECT);
    check(GetPixel(dc,width/2,px(4))==RGB(37,99,235),"hidden focus ring leaves the primary fill intact");
    // Nonzero origins exercise partial repaints of menu rows and tab strips.
    PatBlt(dc,0,0,width,height,BLACKNESS);
    const RECT dirty{px(8),px(6),width-px(8),height-px(6)};
    {
        ui::drawing::PaintBuffer buffer(dc,dirty);
        ui::drawing::solidRect(buffer.context(),dirty,RGB(255,255,255));
    }
    check(GetPixel(dc,dirty.left,dirty.top)==RGB(255,255,255) &&
          GetPixel(dc,dirty.right-1,dirty.bottom-1)==RGB(255,255,255) &&
          GetPixel(dc,dirty.left-1,dirty.top)==RGB(0,0,0) &&
          GetPixel(dc,dirty.right,dirty.bottom)==RGB(0,0,0),
          "partial buffering preserves the paint origin and surrounding pixels");

    const auto oldPen=GetCurrentObject(dc,OBJ_PEN),oldBrush=GetCurrentObject(dc,OBJ_BRUSH);
    const auto oldInk=GetDCPenColor(dc),oldFill=GetDCBrushColor(dc);
    ui::drawing::roundedRect(dc,dirty,RGB(240,245,250),RGB(37,99,235),px(8),px(1));
    check(GetCurrentObject(dc,OBJ_PEN)==oldPen && GetCurrentObject(dc,OBJ_BRUSH)==oldBrush &&
          GetDCPenColor(dc)==oldInk && GetDCBrushColor(dc)==oldFill,
          "rounded drawing restores GDI objects and colors");
    gRequestToolbarHot=oldHot;
    SelectObject(dc,previous);
    DeleteObject(surface);
    DeleteDC(dc);
    ReleaseDC(gWindow,screen);
}

static void finish(const std::shared_ptr<TabState>& tab,bool success,bool cancelled=false,unsigned status=200) {
    auto done=new HttpCompletion();done->tab=tab;done->result.transportSuccess=success;done->result.cancelled=cancelled;
    done->result.statusCode=status;done->result.statusText=L"Test";done->result.durationMs=42;
    done->result.rawBody="{\"new\":true}";done->result.prettyBody="{\n  \"new\": true\n}";done->result.errorMessage=L"模拟连接失败";
    SendMessageW(gWindow,WM_HTTP_DONE,(WPARAM)done,0);
}
static RECT boundsInWindow(HWND control) {
    RECT bounds{};GetWindowRect(control,&bounds);MapWindowPoints(nullptr,gWindow,(POINT*)&bounds,2);return bounds;
}
static void checkSidebarLayout() {
    const RECT frame=boundsInWindow(gSearchFrame),edit=boundsInWindow(gSearch);
    const RECT add=boundsInWindow(gAddFolder),environment=boundsInWindow(gEnvironment);
    check(frame.top==environment.top&&frame.bottom==environment.bottom&&
          add.top==frame.top&&add.bottom==frame.bottom&&add.left>frame.right&&
          edit.left>=frame.left+px(24)&&edit.right<frame.right&&edit.top>frame.top&&edit.bottom<frame.bottom&&
          edit.bottom-edit.top>=fontTextHeight(gSearch,gUiFont),
          "sidebar actions align with the toolbar and the search text fits next to its icon");

    HDC dc=GetDC(gTree);
    auto oldFont=SelectObject(dc,gTreeMethodFont);
    const int x=px(40);
    const RECT label{x,0,px(300),px(TREE_ROW_HEIGHT)};
    const int center=treeChevronX(x);
    check(center+px(4)<x&&treeChevronContains(x,center-px(4))&&treeChevronContains(x,center+px(4))&&
          !treeChevronContains(x,x),"the full chevron is clickable without covering the method text");
    bool fits=true;
    for(const auto method:{L"GET",L"POST",L"PUT",L"PATCH",L"DELETE",L"HEAD",L"OPTIONS"}){
        SIZE text{};
        GetTextExtentPoint32W(dc,method,(int)wcslen(method),&text);
        const auto methodRect=treeMethodRect(label,text.cx);
        fits&=methodRect.left==x&&methodRect.right==x+text.cx&&text.cy<=methodRect.bottom-methodRect.top;
    }
    check(treeMethodRect(label,px(200)).right==x+px(TREE_METHOD_MAX_WIDTH),
          "unusually long methods leave room for the request name");
    SelectObject(dc,oldFont);ReleaseDC(gTree,dc);
    check(fits,"all HTTP methods share a left edge and use only their measured width");
}
static LRESULT CALLBACK observeRequestSelection(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR data) {
    if(message==WM_NOTIFY){auto header=(NMHDR*)l;if(header->hwndFrom==gRequestTabs&&header->code==TCN_SELCHANGE)++*(int*)data;}
    return DefSubclassProc(h,message,w,l);
}
static void runRequestTabTests(ApiRequest* request,ApiRequest* second) {
    const UINT originalDpi=gDpi;const int originalSidebar=gData.sidebarWidth;RECT originalWindow{};GetWindowRect(gWindow,&originalWindow);
    updateTabOverflow();
    RECT client{},first{};GetClientRect(gRequestTabs,&client);TabCtrl_GetItemRect(gRequestTabs,0,&first);
    HDC screen=GetDC(gRequestTabs),buffer=CreateCompatibleDC(screen);
    HBITMAP bitmap=CreateCompatibleBitmap(screen,client.right,client.bottom);auto oldBitmap=SelectObject(buffer,bitmap);
    PatBlt(buffer,0,0,client.right,client.bottom,BLACKNESS);
    SendMessageW(gRequestTabs,WM_PRINTCLIENT,(WPARAM)buffer,PRF_CLIENT);
    RECT card=requestTabCardRect(gRequestTabs,0),closeButton=requestTabCloseRect(gRequestTabs,0);
    int titleInk=0;
    for(int y=card.top+px(5);y<card.bottom-px(5);++y)
        for(int x=card.left+px(9);x<closeButton.left-px(8);++x)
            if(GetRValue(GetPixel(buffer,x,y))<100)++titleInk;
    check(titleInk>10,"request tab paints the interface name before the close button");
    SelectObject(buffer,oldBitmap);DeleteObject(bitmap);DeleteDC(buffer);ReleaseDC(gRequestTabs,screen);

    openRequest(second);openRequest(request);updateTabOverflow();auto active=selectedTab();
    RECT clean{},dirty{};TabCtrl_GetItemRect(gRequestTabs,0,&clean);
    const wstring originalUrl=textOf(gUrl);setText(gUrl,L"http://127.0.0.1/keep-current-draft");updateDirtyStatus();updateTabOverflow();
    TabCtrl_GetItemRect(gRequestTabs,0,&dirty);
    check(clean.right-clean.left==dirty.right-dirty.left,"dirty status does not shift request tab widths");
    int selectionChanges=0,prompts=closePrompts;const auto count=gTabs.size();
    SetWindowSubclass(gWindow,observeRequestSelection,71,(DWORD_PTR)&selectionChanges);
    RECT close=requestTabCloseRect(gRequestTabs,1);
    SendMessageW(gRequestTabs,WM_MOUSEMOVE,0,MAKELPARAM((close.left+close.right)/2,(close.top+close.bottom)/2));
    SendMessageW(gRequestTabs,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM((close.left+close.right)/2,(close.top+close.bottom)/2));
    SendMessageW(gRequestTabs,WM_LBUTTONUP,0,MAKELPARAM((close.left+close.right)/2,(close.top+close.bottom)/2));
    RemoveWindowSubclass(gWindow,observeRequestSelection,71);
    check(gTabs.size()+1==count&&selectedTab()==active&&selectionChanges==0&&closePrompts==prompts&&
          textOf(gUrl)==L"http://127.0.0.1/keep-current-draft"&&tabDirty(*active),
          "closing an inactive request tab never selects it or changes the current draft");
    setText(gUrl,originalUrl);updateDirtyStatus();

    // Local requests exercise overflow without adding anything to the saved workspace.
    std::vector<std::unique_ptr<ApiRequest>> overflow;
    for(int i=0;i<8;++i){
        auto extra=std::make_unique<ApiRequest>();extra->id="tab-overflow-"+std::to_string(i);
        extra->name="请求标签滚动测试 "+std::to_string(i);extra->url="http://127.0.0.1/test";
        if(i==7)extra->name="集团数据汇总（0本月、1月环比、2月同比、3本年、4年环比、5本季、6季同比）";
        openRequest(extra.get());overflow.push_back(std::move(extra));
    }
    int baselineHeight=0;
    for(UINT dpi:{96u,144u,192u}){
        gData.sidebarWidth=420;RECT proposed{0,0,MulDiv(980,(int)dpi,96),MulDiv(640,(int)dpi,96)};
        SendMessageW(gWindow,WM_DPICHANGED,MAKEWPARAM(dpi,dpi),(LPARAM)&proposed);
        updateTabOverflow();
        RECT tabs=boundsInWindow(gRequestTabs),scroll=boundsInWindow(gTabOverflow),last{};
        TabCtrl_GetItemRect(gRequestTabs,TabCtrl_GetItemCount(gRequestTabs)-1,&last);
        check(last.right-last.left<=px(REQUEST_TAB_MAX_WIDTH),"long request title stays within the tab width limit at every DPI");
        if(dpi==96)baselineHeight=tabs.bottom-tabs.top;
        check(tabs.bottom-tabs.top==MulDiv(baselineHeight,(int)dpi,96),"request strip scales with DPI");
        check((GetWindowLongPtrW(gTabOverflow,GWL_STYLE)&WS_VISIBLE)&&gFirstVisibleTab>0&&gPastVisibleTab==(int)gTabs.size(),
              "overflow lists hidden tabs while the selected last tab stays visible");
        RECT environment=boundsInWindow(gEnvironment);
        check(scroll.top==environment.top&&scroll.bottom==environment.bottom,"overflow and environment buttons align at every DPI");
        check(last.right<=gTabClipStart+gTabClipWidth&&scroll.right<=environment.left,
              "visible tabs fit completely beside the overflow and environment buttons");
    }
    ShowWindow(gWindow,SW_SHOWNOACTIVATE);
    SetFocus(gUrl);
    SendMessageW(gTabOverflow,WM_MOUSEMOVE,0,0);
    HWND popup=gOverflowList;
    check(popup&&GetFocus()==gUrl,"hover opens overflow without taking the URL editor focus");
    if(popup){
        RECT bounds{};GetWindowRect(popup,&bounds);
        int width=bounds.right-bounds.left,height=bounds.bottom-bounds.top;
        HDC popupScreen=GetDC(popup),dc=CreateCompatibleDC(popupScreen);
        HBITMAP popupBitmap=CreateCompatibleBitmap(popupScreen,width,height);
        auto old=SelectObject(dc,popupBitmap);
        SendMessageW(popup,WM_PRINT,reinterpret_cast<WPARAM>(dc),PRF_CLIENT|PRF_NONCLIENT);
        bool joined=true;
        for(int y:{px(TAB_POPUP_RADIUS)/2,height-1-px(TAB_POPUP_RADIUS)/2}){
            bool left=false,right=false;
            for(int x=0;x<px(TAB_POPUP_RADIUS);++x){
                left|=GetPixel(dc,x,y)==COLOR_BORDER;
                right|=GetPixel(dc,width-1-x,y)==COLOR_BORDER;
            }
            joined&=left&&right;
        }
        check(joined,"all four popup corners draw their rounded outline");
        SelectObject(dc,old);DeleteObject(popupBitmap);DeleteDC(dc);ReleaseDC(popup,popupScreen);
    }
    int previousChoice=closeChoice;closeChoice=IDNO;
    for(int i=0;i<2&&popup&&gOverflowList==popup&&gOverflowRows.size()>1;++i){
        auto before=gTabs.size();
        RECT item{};SendMessageW(popup,LB_GETITEMRECT,1,(LPARAM)&item);
        LPARAM point=MAKELPARAM(item.right-px(12),(item.top+item.bottom)/2);
        SendMessageW(popup,WM_LBUTTONDOWN,MK_LBUTTON,point);
        SendMessageW(popup,WM_LBUTTONUP,0,point);
        check(gOverflowList==popup&&gTabs.size()+1==before,"closing a hidden row updates the same popup in place");
    }
    closeChoice=previousChoice;
    if(gOverflowList)DestroyWindow(gOverflowList);
    ShowWindow(gWindow,SW_HIDE);
    while(gTabs.size()>1)closeTab((int)gTabs.size()-1,false);
    gData.sidebarWidth=originalSidebar;SendMessageW(gWindow,WM_DPICHANGED,MAKEWPARAM(originalDpi,originalDpi),(LPARAM)&originalWindow);
    openRequest(request);updateTabOverflow();updateDirtyStatus();
}
static void runEntryTableTests(ApiRequest* request) {
    const auto originalQuery=request->query;const auto originalContent=RequestContent::from(*request);
    const UINT originalDpi=gDpi;RECT originalWindow{};GetWindowRect(gWindow,&originalWindow);
    HWND header=ListView_GetHeader(gKvList);RECT first{},checkboxColumn{};
    ListView_GetItemRect(gKvList,0,&first,LVIR_BOUNDS);Header_GetItemRect(header,0,&checkboxColumn);
    MapWindowPoints(header,gKvList,(POINT*)&checkboxColumn,2);
    const LPARAM click=MAKELPARAM((checkboxColumn.left+checkboxColumn.right)/2,(first.top+first.bottom)/2);
    const bool originallyChecked=ListView_GetCheckState(gKvList,0)!=FALSE;
    SendMessageW(gKvList,WM_LBUTTONDOWN,MK_LBUTTON,click);
    const bool checkedAfterDown=ListView_GetCheckState(gKvList,0)!=FALSE;
    SendMessageW(gKvList,WM_LBUTTONUP,0,click);
    check(checkedAfterDown!=originallyChecked&&(ListView_GetCheckState(gKvList,0)!=FALSE)==checkedAfterDown&&
          request->query[0].enabled==checkedAfterDown,"a checkbox mouse click toggles exactly once and updates the request");
    SendMessageW(gKvList,WM_LBUTTONDOWN,MK_LBUTTON,click);SendMessageW(gKvList,WM_LBUTTONUP,0,click);

    // Exercise the real paint path before reading the list back into the request.
    RECT client{};GetClientRect(gKvList,&client);HDC screen=GetDC(gKvList),buffer=CreateCompatibleDC(screen);
    HBITMAP bitmap=CreateCompatibleBitmap(screen,client.right,client.bottom);auto oldBitmap=SelectObject(buffer,bitmap);
    SendMessageW(gKvList,WM_PRINTCLIENT,(WPARAM)buffer,PRF_CLIENT);
    SelectObject(buffer,oldBitmap);DeleteObject(bitmap);DeleteDC(buffer);ReleaseDC(gKvList,screen);
    saveEditor();int trailing=ListView_GetItemCount(gKvList)-1;bool empty=true;
    for(int column=1;column<=4;++column)empty=empty&&listCellText(gKvList,trailing,column).empty();
    check(empty&&RequestContent::from(*request)==originalContent,
          "painting the add-parameter hint keeps placeholder text out of request data");
    ListView_SetItemState(gKvList,-1,0,LVIS_SELECTED|LVIS_FOCUSED);
    ListView_SetItemState(gKvList,trailing,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);
    SendMessageW(gKvList,WM_KEYDOWN,VK_SPACE,0);
    check(gCellEditor&&gEditRow==trailing&&gEditColumn==1&&ListView_GetCheckState(gKvList,trailing),
          "Space on the add-parameter row starts editing without silently disabling the new entry");
    setText(gCellEditor,L"added_from_trailing_row");commitCellEditor();
    trailing=ListView_GetItemCount(gKvList)-1;empty=true;
    for(int column=1;column<=4;++column)empty=empty&&listCellText(gKvList,trailing,column).empty();
    check(request->query.size()==originalQuery.size()+1&&request->query.back().key=="added_from_trailing_row"&&
          ListView_GetItemCount(gKvList)==(int)request->query.size()+1&&empty,
          "editing the trailing parameter row appends one entry and preserves exactly one empty row");

    for(UINT dpi:{96u,144u,192u}){
        RECT proposed{0,0,MulDiv(1280,(int)dpi,96),MulDiv(820,(int)dpi,96)};
        SendMessageW(gWindow,WM_DPICHANGED,MAKEWPARAM(dpi,dpi),(LPARAM)&proposed);
        RECT row{},heading=boundsInWindow(header);ListView_GetItemRect(gKvList,1,&row,LVIR_BOUNDS);
        check(std::abs((int)(row.bottom-row.top)-px(32))<=1&&std::abs((int)(heading.bottom-heading.top)-px(32))<=1,
              "native parameter rows and header remain 32 DIPs at 100/150/200 percent");
        RECT value{};ListView_GetSubItemRect(gKvList,1,2,LVIR_BOUNDS,&value);
        LVHITTESTINFO hit{};hit.pt={(value.left+value.right)/2,(value.top+value.bottom)/2};ListView_SubItemHitTest(gKvList,&hit);
        check(hit.iItem==1&&hit.iSubItem==2,"native parameter hit testing matches the displayed cell at every DPI");
        for(int column:{2,3}){
            editListCell(1,column,true);RECT cell=entryCellBounds(1,column);
            MapWindowPoints(gKvList,gWindow,(POINT*)&cell,2);RECT editor=boundsInWindow(gCellEditor);
            check(gCellEditor&&gEditRow==1&&gEditColumn==column&&editor.top>=cell.top&&editor.bottom<=cell.bottom&&
                  editor.left>=cell.left&&editor.right<=cell.right,"text and type editors fit inside their parameter cells at every DPI");
            setText(gCellEditor,L"uncommitted draft");HWND editing=gCellEditor;
            MapWindowPoints(gWindow,gKvList,(POINT*)&editor,2);
            // An offscreen paint makes any write over the live editor detectable,
            // without requiring an unlocked desktop or relying on caret timing.
            RECT area{};GetClientRect(gKvList,&area);HDC dc=GetDC(gKvList),canvas=CreateCompatibleDC(dc);
            HBITMAP editorBitmap=CreateCompatibleBitmap(dc,area.right,area.bottom);auto old=SelectObject(canvas,editorBitmap);
            PatBlt(canvas,0,0,area.right,area.bottom,BLACKNESS);
            NMLVCUSTOMDRAW draw{};draw.nmcd.dwDrawStage=CDDS_ITEMPREPAINT;draw.nmcd.dwItemSpec=1;draw.nmcd.hdc=canvas;
            drawEntryList(&draw);
            bool intact=true;
            for(int y:{editor.top,(editor.top+editor.bottom)/2,editor.bottom-1})
                for(int x:{editor.left,(editor.left+editor.right)/2,editor.right-1})
                    intact=intact&&GetPixel(canvas,x,y)==RGB(0,0,0);
            check(intact&&GetPixel(canvas,row.right-px(2),(row.top+row.bottom)/2)==RGB(242,247,255),
                  "row repaint preserves the live editor pixels while painting the surrounding row at every DPI");
            RECT name=entryCellBounds(1,1),description=entryCellBounds(1,4),remove=entryCellBounds(1,5);
            for(const RECT& hover:{name,description,remove})SendMessageW(gKvList,WM_MOUSEMOVE,0,MAKELPARAM((hover.left+hover.right)/2,(hover.top+hover.bottom)/2));
            SendMessageW(gKvList,WM_MOUSELEAVE,0,0);
            check(gCellEditor==editing&&textOf(editing)==L"uncommitted draft"&&entryCellText(1,column)!=L"uncommitted draft",
                  "moving across a row and its delete action retains the same uncommitted editor");
            commitCellEditor(false);drawEntryList(&draw);
            check(GetPixel(canvas,editor.right-px(2),editor.top+px(2))!=RGB(0,0,0),
                  "closing a parameter editor lets the table repaint the previously covered area");
            SelectObject(canvas,old);DeleteObject(editorBitmap);DeleteDC(canvas);ReleaseDC(gKvList,dc);
        }
    }

    const int savedHeight=gData.requestPanelHeight;
    const bool wasManual=gData.requestPanelHeightManual;
    // The last synthetic DPI above leaves a 2560x1640 window. On a small
    // desktop Windows can clip it when shown, changing the legal drag range.
    SendMessageW(gWindow,WM_DPICHANGED,MAKEWPARAM(originalDpi,originalDpi),(LPARAM)&originalWindow);
    ShowWindow(gWindow,SW_SHOWNOACTIVATE);
    RedrawWindow(gWindow,nullptr,nullptr,RDW_INVALIDATE|RDW_ALLCHILDREN|RDW_UPDATENOW);
    RECT windowClient{};GetClientRect(gWindow,&windowClient);
    const int high=std::clamp(dip(windowClient.bottom)-350,200,310);
    const int x=px(gData.sidebarWidth+40);
    const int divider=REQUEST_EDITOR_TOP+editorPanelHeight(dip(windowClient.bottom));
    SendMessageW(gWindow,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(x,px(divider)));
    bool framesComplete=gResizePanels;
    for(int frame=0;frame<32;++frame){
        int height=frame%2?185:high;
        int y=px(REQUEST_EDITOR_TOP+height);
        SendMessageW(gWindow,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(x,y));
        RECT tabs=boundsInWindow(gResponseTabs),list=boundsInWindow(gKvList);
        const bool tabsDirty=GetUpdateRect(gResponseTabs,nullptr,FALSE)!=FALSE;
        const bool listDirty=GetUpdateRect(gKvList,nullptr,FALSE)!=FALSE;
        const bool complete=tabs.top==px(REQUEST_EDITOR_TOP+height+4)&&list.bottom<=y&&!tabsDirty&&!listDirty;
        if(!complete&&framesComplete)
            std::cout<<"Splitter frame "<<frame<<" dpi="<<gDpi<<" height="<<height<<" client="<<windowClient.bottom
                     <<" tabs="<<tabs.top<<" list="<<list.bottom<<" dirty="<<tabsDirty<<","<<listDirty<<"\n";
        framesComplete=framesComplete&&complete;
    }
    SendMessageW(gWindow,WM_LBUTTONUP,0,MAKELPARAM(x,px(REQUEST_EDITOR_TOP+185)));
    check(framesComplete&&!gResizePanels&&gData.requestPanelHeight==185,
          "rapid vertical splitter reversals paint the parameter list and response toolbar before release");
    ShowWindow(gWindow,SW_HIDE);
    gData.requestPanelHeight=savedHeight;gData.requestPanelHeightManual=wasManual;
    layout(windowClient.right,windowClient.bottom);
    request->query.clear();
    for(int i=0;i<40;++i)request->query.push_back({true,"scroll-row-"+std::to_string(i),"before","string",""});
    fillEntryList(gKvList,request->query);editListCell(0,2,true);setText(gCellEditor,L"committed_before_scroll");
    HWND editing=gCellEditor;const int top=ListView_GetTopIndex(gKvList);
    SendMessageW(gKvList,WM_VSCROLL,SB_LINEDOWN,0);
    check(!gCellEditor&&!IsWindow(editing)&&request->query[0].value=="committed_before_scroll"&&ListView_GetTopIndex(gKvList)>top,
          "scrolling commits the current parameter edit and removes its overlay before moving rows");

    commitCellEditor(false);request->query=originalQuery;fillEntryList(gKvList,request->query);
    gFocusedEntryColumn=1;ListView_SetItemState(gKvList,-1,0,LVIS_SELECTED|LVIS_FOCUSED);updateDirtyStatus();
    check(RequestContent::from(*request)==originalContent,"parameter table checks restore the original request fixture");
}
struct QueryListUpdates {
    int reads=0, writes=0, resets=0;
};
static LRESULT CALLBACK observeQueryList(HWND h,UINT msg,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR data) {
    auto& updates=*reinterpret_cast<QueryListUpdates*>(data);
    if (msg==LVM_GETITEMTEXTW) ++updates.reads;
    if (msg==LVM_SETITEMTEXTW) ++updates.writes;
    if (msg==LVM_DELETEALLITEMS || msg==LVM_INSERTITEMW) ++updates.resets;
    return DefSubclassProc(h,msg,w,l);
}
static void runUrlParamSyncTests(ApiRequest* request,ApiRequest* second) {
    const RequestContent original=RequestContent::from(*request);
    const int previousSaveCalls=saveCalls;
    ApiRequest legacy;legacy.url="https://example.invalid/legacy?from_url=a%2Fb#anchor";
    legacy.query={{true,"from_grid","2"}};normalizeStoredUrlQuery(legacy);normalizeStoredUrlQuery(legacy);
    check(legacy.url=="https://example.invalid/legacy#anchor"&&legacy.query.size()==2&&
          buildRequestUrl({"GET",legacy.url,legacy.query})==
              "https://example.invalid/legacy?from_url=a%2Fb&from_grid=2#anchor",
          "opening an older URL merges raw and table query entries once");
    AppData legacyWorkspace;auto legacyFolder=std::make_unique<ApiFolder>();
    auto legacyRequest=std::make_unique<ApiRequest>();legacyRequest->url="https://example.invalid/old?request=1";
    auto legacyCase=std::make_unique<ApiRequestCase>();legacyCase->url="https://example.invalid/old?case=2";
    legacyRequest->cases.push_back(std::move(legacyCase));legacyFolder->requests.push_back(std::move(legacyRequest));
    legacyWorkspace.folders.push_back(std::move(legacyFolder));normalizeWorkspaceUrlQueries(legacyWorkspace);
    const WorkspaceContent normalizedBaseline=WorkspaceContent::from(legacyWorkspace);
    normalizeWorkspaceUrlQueries(legacyWorkspace);
    check(legacyWorkspace.folders[0]->requests[0]->query.size()==1&&
          legacyWorkspace.folders[0]->requests[0]->cases[0]->query.size()==1&&
          WorkspaceContent::from(legacyWorkspace)==normalizedBaseline,
          "startup normalizes older requests and cases once before establishing the saved baseline");
    ApiRequest repeatedKey;repeatedKey.url="https://example.invalid/duplicates";
    repeatedKey.query={{true,"tag","a","","first note"},{true,"tag","b","","second note"}};
    int previousPage=gEditorPage;gEditorPage=1;
    acceptEditedUrl(L"https://example.invalid/duplicates?tag=b&tag=b",repeatedKey);
    gEditorPage=previousPage;
    check(repeatedKey.query.size()==2&&repeatedKey.query[0].description=="first note"&&
          repeatedKey.query[1].description=="second note",
          "editing duplicate parameter values keeps each row's description in place");
    const wstring pasted=L"https://example.invalid/items?tag=one&tag=two&empty=&flag&word=%E4%B8%AD%E6%96%87&space=a+b#part";
    setText(gUrl,pasted);
    check(textOf(gUrl)==pasted&&request->url=="https://example.invalid/items#part"&&request->query.size()==6&&
          request->query[0].key=="tag"&&request->query[1].key=="tag"&&request->query[2].value.empty()&&
          request->query[3].key=="flag"&&request->query[4].value=="中文"&&request->query[5].value=="a b"&&
          ListView_GetItemCount(gKvList)==7,
          "pasting a URL exposes duplicate, empty, bare and encoded query entries in Params");
    check(buildRequestUrl(snapshotCurrent())==
          "https://example.invalid/items?tag=one&tag=two&empty=&flag=&word=%E4%B8%AD%E6%96%87&space=a%20b#part",
          "the request sends parsed entries once and keeps the URL fragment (bare flags normalize to flag=)");
    ListView_SetCheckState(gKvList,1,FALSE);
    check(!request->query[1].enabled&&textOf(gUrl).find(L"tag=two")==wstring::npos&&
          buildRequestUrl(snapshotCurrent()).find("tag=two")==string::npos,
          "disabling a pasted parameter removes it from the displayed and sent URL");
    editListCell(0,2,true);setText(gCellEditor,L"changed value");commitCellEditor();
    check(request->query[0].value=="changed value"&&textOf(gUrl).find(L"tag=changed%20value")!=wstring::npos&&
          buildRequestUrl(snapshotCurrent()).find("tag=changed%20value")!=string::npos,
          "editing a parameter updates the displayed and sent URL with encoding");
    request->query[0].description="keep enabled note";
    request->query[1].description="keep disabled note";loadEditor();
    QueryListUpdates updates;
    ListView_SetItemState(gKvList,1,LVIS_SELECTED,LVIS_SELECTED);
    SetWindowSubclass(gKvList,observeQueryList,77,(DWORD_PTR)&updates);
    wstring editedVisible=textOf(gUrl);
    size_t changedAt=editedVisible.find(L"tag=changed%20value");
    check(changedAt!=wstring::npos,"URL fixture contains the enabled parameter to edit");
    if(changedAt!=wstring::npos)editedVisible.replace(changedAt,wcslen(L"tag=changed%20value"),L"tag=updated");
    setText(gUrl,editedVisible);
    check(!updates.reads && !updates.resets && updates.writes==1 &&
          ListView_GetNextItem(gKvList,-1,LVNI_SELECTED)==1,
          "a URL value edit updates just one cell and leaves selection on the disabled duplicate");
    updates={};
    setText(gUrl,editedVisible+L"-other");
    setText(gUrl,editedVisible);
    RemoveWindowSubclass(gKvList,observeQueryList,77);
    check(!updates.reads && !updates.resets && !updates.writes && sameEntries(readEntryList(gKvList),request->query),
          "fragment-only URL edits neither read nor repopulate the parameter list");
    check(request->query.size()==6&&request->query[0].value=="updated"&&
          request->query[0].description=="keep enabled note"&&!request->query[1].enabled&&
          request->query[1].description=="keep disabled note"&&
          ListView_GetItemCount(gKvList)==7,
          "editing a visible URL parameter keeps disabled Params rows and row descriptions");
    setText(gUrl,L"https://example.invalid/items?empty=&tag=updated&flag&word=a&space=b");
    check(request->query.size()==6 && request->query[2].description=="keep enabled note" &&
          !request->query[1].enabled && sameEntries(readEntryList(gKvList),request->query),
          "reordering URL keys moves their descriptions without moving disabled rows");
    setText(gUrl,L"https://example.invalid/items?tag=updated&");
    check(request->query.size()==6&&!request->query[1].enabled&&
          buildRequestUrl(snapshotCurrent())=="https://example.invalid/items?tag=updated&",
          "an unfinished query keeps Params rows without appending them to the sent draft");
    openRequest(second);openRequest(request);
    check(textOf(gUrl)==L"https://example.invalid/items?tag=updated&"&&request->query.size()==6,
          "switching tabs preserves the unfinished query and its last complete Params rows");
    setText(gUrl,editedVisible);
    check(request->query.size()==6&&!request->query[1].enabled&&
          request->query[1].description=="keep disabled note",
          "finishing a query edit restores its disabled Params rows");
    const string finalUrl=buildRequestUrl(snapshotCurrent());
    openRequest(second);openRequest(request);
    check(buildRequestUrl(snapshotCurrent())==finalUrl&&request->query.size()==6&&
          textOf(gUrl)==toWide(finalUrl),"switching request tabs keeps Params synchronized without duplicate query entries");
    check(saveNow()&&request->url=="https://example.invalid/items#part"&&request->query.size()==6,
          "saving stores the address and query separately without duplicating the URL query");
    for(int row=0;row<6;++row)ListView_SetCheckState(gKvList,row,FALSE);
    setText(gUrl,L"https://example.invalid/renamed#part");
    bool allDisabled=request->query.size()==6;
    for(const auto& entry:request->query)allDisabled=allDisabled&&!entry.enabled;
    check(allDisabled&&request->url=="https://example.invalid/renamed#part"&&
          buildRequestUrl(snapshotCurrent())=="https://example.invalid/renamed#part",
          "editing the path keeps query rows when every parameter is disabled");
    ListView_SetCheckState(gKvList,0,TRUE);
    setText(gUrl,L"https://example.invalid/renamed#part");
    bool keptDisabled=request->query.size()==5;
    for(const auto& entry:request->query)keptDisabled=keptDisabled&&!entry.enabled;
    check(keptDisabled&&buildRequestUrl(snapshotCurrent())=="https://example.invalid/renamed#part",
          "removing the visible query clears enabled parameters but keeps disabled rows");
    setText(gUrl,L"https://example.invalid/draft?");openRequest(second);openRequest(request);
    check(textOf(gUrl)==L"https://example.invalid/draft?"&&request->query.size()==5,
          "switching tabs preserves an unfinished question mark in the URL");
    setText(gUrl,L"https://example.invalid/draft?term=%");openRequest(second);openRequest(request);
    check(textOf(gUrl)==L"https://example.invalid/draft?term=%"&&request->query.size()==5,
          "switching tabs preserves an unfinished percent escape in the URL");
    setText(gUrl,L"https://example.invalid/draft?term=%20");
    check(request->url=="https://example.invalid/draft"&&request->query.size()==6&&request->query.back().value==" "&&
          buildRequestUrl(snapshotCurrent())=="https://example.invalid/draft?term=%20",
          "finishing a percent escape creates an editable Params row, keeps disabled rows, and sends it once");
    ApiRequestCase* requestCase=request->cases.front().get();const CaseContent originalCase=CaseContent::from(*requestCase);
    openRequest(request,requestCase);setText(gUrl,L"https://example.invalid/case?case=one&case=two#result");
    check(selectedTab()->caseSnapshot->url=="https://example.invalid/case#result"&&
          selectedTab()->caseSnapshot->query.size()==2&&
          buildRequestUrl(snapshotCurrent())=="https://example.invalid/case?case=one&case=two#result",
          "a case URL populates its own Params rows and sends duplicate names once");
    openRequest(second);openRequest(request,requestCase);
    check(textOf(gUrl)==L"https://example.invalid/case?case=one&case=two#result"&&
          selectedTab()->caseSnapshot->query.size()==2&&saveNow()&&
          requestCase->url=="https://example.invalid/case#result"&&requestCase->query.size()==2,
          "switching and saving a case keeps its URL and Params synchronized");
    originalCase.apply(*requestCase);originalCase.request.apply(*selectedTab()->caseSnapshot);loadEditor();
    openRequest(request);
    original.apply(*request);loadEditor();saveNow();saveCalls=previousSaveCalls;
    check(RequestContent::from(*request)==original,"URL/Params checks restore the original request fixture");
}
static LRESULT CALLBACK countSelectionUpdates(HWND h,UINT msg,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR count){
    if(msg==LB_SETCURSEL)++*reinterpret_cast<int*>(count);
    return DefSubclassProc(h,msg,w,l);
}

static void runRequestToolbarTests(ApiRequest* request) {
    SendMessageW(gSaveMore,BM_CLICK,0,0);
    check(gToolbarList&&SendMessageW(gToolbarList,LB_GETCOUNT,0,0)==2&&gToolbarRows.front().enabled&&
          gToolbarRows.front().command==IDM_SAVE_CASE&&gToolbarRows.back().command==IDM_SAVE_ALL,
          "Save offers separate save-case and explicit Save All actions");
    if(gToolbarList){
        SendMessageW(gToolbarList,LB_SETCURSEL,static_cast<WPARAM>(-1),0);
        int changes=0;SetWindowSubclass(gToolbarList,countSelectionUpdates,52,reinterpret_cast<DWORD_PTR>(&changes));
        for(int x=2;x<25;++x)SendMessageW(gToolbarList,WM_MOUSEMOVE,0,MAKELPARAM(x,px(10)));
        check(changes==1,"moving across a toolbar popup row highlights it only once");
        RemoveWindowSubclass(gToolbarList,countSelectionUpdates,52);
        SendMessageW(gToolbarList,WM_KEYDOWN,VK_ESCAPE,0);
    }
    const auto originalContent=RequestContent::from(*request);const wstring originalUrl=textOf(gUrl),originalMethod=textOf(gMethod);
    const UINT originalDpi=gDpi;const int originalSidebar=gData.sidebarWidth;RECT originalWindow{};GetWindowRect(gWindow,&originalWindow);
    const wstring address=L"https://example.invalid/接口?name=中文&query="+wstring(180,L'x');
    SendMessageW(gUrl,EM_SETSEL,0,-1);SendMessageW(gUrl,EM_REPLACESEL,TRUE,(LPARAM)address.c_str());
    check(textOf(gUrl)==address&&request->url=="https://example.invalid/接口"&&request->query.size()==2&&
          request->query[0].value=="中文"&&buildRequestUrl(snapshotCurrent()).find("name=%E4%B8%AD%E6%96%87")!=string::npos,
          "native URL editing keeps Unicode and long queries visible and sends each parameter once");
    SendMessageW(gUrl,WM_CHAR,VK_RETURN,0);
    check(textOf(gUrl)==address,"Enter in the URL field never inserts a newline");
    SetFocus(gUrl);SetFocus(gMethod);
    check(textOf(gUrl)==address&&request->url=="https://example.invalid/接口"&&request->query.size()==2,
          "focusing the method selector preserves URL text and request address");
    SendMessageW(gMethod,CB_SETCURSEL,3,0);SendMessageW(gWindow,WM_COMMAND,MAKEWPARAM(IDC_METHOD,CBN_SELCHANGE),(LPARAM)gMethod);
    check(textOf(gUrl)==address&&request->url=="https://example.invalid/接口"&&request->method=="PATCH",
          "switching request method preserves the visible URL and request address");
    RECT frameBounds{},urlBounds{};GetClientRect(gUrlFrame,&frameBounds);GetWindowRect(gUrl,&urlBounds);
    MapWindowPoints(nullptr,gUrlFrame,(POINT*)&urlBounds,2);
    HDC screen=GetDC(gUrlFrame),buffer=CreateCompatibleDC(screen);
    HBITMAP bitmap=CreateCompatibleBitmap(screen,frameBounds.right,frameBounds.bottom);
    auto oldBitmap=SelectObject(buffer,bitmap);FillRect(buffer,&frameBounds,gWhiteBrush);
    int urlCenterX=(urlBounds.left+urlBounds.right)/2,urlCenterY=(urlBounds.top+urlBounds.bottom)/2;
    SetPixelV(buffer,urlCenterX,urlCenterY,RGB(255,0,255));
    DRAWITEMSTRUCT frameDraw{};frameDraw.CtlID=IDC_URL_FRAME;frameDraw.hwndItem=gUrlFrame;
    frameDraw.hDC=buffer;frameDraw.rcItem=frameBounds;drawRequestControl(&frameDraw);
    check(GetPixel(buffer,urlCenterX,urlCenterY)==RGB(255,0,255),
          "URL frame repaint does not cover pixels inside the URL editor");
    COLORREF edge=GetPixel(buffer,frameBounds.right/2,0);
    bool blended=false;
    for(int x=1;x<=px(REQUEST_CONTROL_CORNER_DIAMETER)/2;++x){
        COLORREF corner=GetPixel(buffer,frameBounds.right-x,0);
        blended|=GetRValue(corner)>GetRValue(edge)&&GetRValue(corner)<255;
    }
    check(blended,"URL corner blends its outline into the white background");
    SelectObject(buffer,oldBitmap);DeleteObject(bitmap);DeleteDC(buffer);ReleaseDC(gUrlFrame,screen);
    gData.environmentHosts={{"A","https://a.test"},{"B","https://b.test:8080"}};
    gData.activeEnvironment="A";auto first=snapshotCurrent();
    gData.activeEnvironment="B";auto second=snapshotCurrent();
    check(first.url==resolveEnvironmentUrl(request->url,"https://a.test")&&
          second.url==resolveEnvironmentUrl(request->url,"https://b.test:8080")&&first.url!=second.url&&
          textOf(gUrl)==address,"switching environments resolves each send while retaining the editable address");
    auto testPage=[](HWND,UINT,UINT_PTR timer,DWORD){
        KillTimer(nullptr,timer);
        HWND page=GetLastActivePopup(gWindow);
        HWND name=GetDlgItem(page,IDC_ENV_NAME);
        check(name!=nullptr,"toolbar opens the environment maintenance page");
        if(!name)return;
        bool adding=textOf(name).empty();
        if(adding){
            SetWindowTextW(name,L"QA");
            SetDlgItemTextW(page,IDC_ENV_HOST,L"https://qa.test/");
        }else{
            check(textOf(name)==L"B","manage opens the active environment");
            SetWindowTextW(name,L"Renamed");
        }
        SendMessageW(page,WM_COMMAND,IDOK,0);
        SendMessageW(page,WM_COMMAND,IDCANCEL,0);
    };
    SetTimer(nullptr,0,50,testPage);
    SendMessageW(gEnvironmentMenu,BM_CLICK,0,0);
    check(gData.activeEnvironment=="Renamed"&&gData.environmentHosts.count("B")==0,"manage page renames the active environment");
    showEnvironmentMenu();
    SendMessageW(gToolbarList,LB_SETCURSEL,SendMessageW(gToolbarList,LB_GETCOUNT,0,0)-1,0);
    SetTimer(nullptr,0,50,testPage);
    SendMessageW(gToolbarList,WM_KEYDOWN,VK_RETURN,0);
    check(gData.activeEnvironment=="QA"&&gData.environmentHosts.at("QA")=="https://qa.test","add menu opens a blank form and saves its host");
    EnvironmentSettings savedEnvironment;
    check(loadEnvironmentSettings(savedEnvironment,testDataPath)&&savedEnvironment.activeEnvironment=="QA"&&savedEnvironment.environmentHosts==gData.environmentHosts,"environment form writes immediately without saving requests");
    SendMessageW(gUrlHost,BM_CLICK,0,0);
    check(gToolbarList&&gToolbarRows[1].addressEntry,"address bar host opens the inline environment list");
    SendMessageW(gToolbarList,LB_SETCURSEL,1,0);
    SendMessageW(gToolbarList,WM_KEYDOWN,VK_RETURN,0);
    check(textOf(gUrlHost)==L"https://a.test"&&textOf(gEnvironment)==L"A"&&
          textOf(gUrl).find(L"/接口?")==0&&snapshotCurrent().url=="https://a.test/接口",
          "address host selector updates both controls and the outgoing request");
    setText(gUrl,L"http://original.test:9090/a?old=1");
    SendMessageW(gUrl,EM_SETSEL,0,-1);
    SendMessageW(gUrl,WM_KEYDOWN,VK_DELETE,1);
    check(textOf(gUrl).empty() && request->url=="http://original.test:9090" && request->query.empty(),
          "deleting an environment path removes its query but keeps the original origin");
    SendMessageW(gUrl,EM_REPLACESEL,TRUE,(LPARAM)L"/b?x=2");
    check(buildRequestUrl(snapshotCurrent())=="https://a.test/b?x=2",
          "the replacement path uses the selected environment for sending");
    gData.activeEnvironment.clear();gData.environmentHosts.clear();refreshEnvironmentButton();
    check(textOf(gUrl)==L"http://original.test:9090/b?x=2" &&
          buildRequestUrl(snapshotCurrent())=="http://original.test:9090/b?x=2",
          "returning to the original host after clearing and retyping restores its scheme and port");
    setText(gUrl,address);
    const DWORD selectedStart=10,selectedEnd=24;
    for(UINT dpi:{96u,120u,144u,168u,192u}){
        auto beforeResize=textOf(gUrl);SendMessageW(gUrl,EM_SETSEL,selectedStart,selectedEnd);
        gData.sidebarWidth=420;RECT proposed{0,0,MulDiv(980,(int)dpi,96),MulDiv(640,(int)dpi,96)};
        SendMessageW(gWindow,WM_DPICHANGED,MAKEWPARAM(dpi,dpi),(LPARAM)&proposed);
        RECT client{};GetClientRect(gWindow,&client);std::vector<RECT> actions;
        for(HWND control:{gEnvironment,gEnvironmentMenu,gMethod,gUrlHost,gUrl,gSave,gSaveMore,gSend,gEditorTabs})actions.push_back(boundsInWindow(control));
        bool usable=true;
        for(size_t i=0;i<actions.size();++i){
            const RECT& rect=actions[i];usable=usable&&rect.left>=0&&rect.right<=client.right&&rect.top>=0&&
                rect.bottom<=client.bottom&&rect.right>rect.left&&rect.bottom>rect.top;
            for(size_t j=i+1;j<actions.size();++j){RECT overlap{};usable=usable&&!IntersectRect(&overlap,&rect,&actions[j]);}
        }
        checkButtonPainting();
        checkSidebarLayout();
        RECT frame=boundsInWindow(gUrlFrame),url=boundsInWindow(gUrl),send=boundsInWindow(gSend),cancel=boundsInWindow(gCancel);
        RECT method=boundsInWindow(gMethod);
        check(method.right==frame.left&&method.top==frame.top&&method.bottom==frame.bottom,
              "method and URL share a continuous outline at every DPI");
        check(usable&&url.left>=frame.left&&url.right<=frame.right&&url.top>=frame.top&&url.bottom<=frame.bottom&&EqualRect(&send,&cancel),
              "request controls stay usable at minimum width and send/cancel share one slot at every DPI");
        RECT save=boundsInWindow(gSave),more=boundsInWindow(gSaveMore),tabs=boundsInWindow(gRequestTabs);
        RECT environment=boundsInWindow(gEnvironment),manage=boundsInWindow(gEnvironmentMenu);
        for(HWND button:{gEnvironment,gEnvironmentMenu,gSave,gSaveMore}){
            RECT r{};GetClientRect(button,&r);
            HDC screenDc=GetDC(button),dc=CreateCompatibleDC(screenDc);
            HBITMAP surface=CreateCompatibleBitmap(screenDc,r.right,r.bottom);
            auto previous=SelectObject(dc,surface);
            DRAWITEMSTRUCT item{};item.CtlID=GetDlgCtrlID(button);item.hwndItem=button;item.rcItem=r;item.hDC=dc;
            drawRequestControl(&item);
            bool right=button==gEnvironmentMenu||button==gSaveMore;
            int cy=r.bottom/2;
            if(right)check(GetPixel(dc,0,cy)==COLOR_BORDER,"split button has an inset divider");
            if(button==gSave)check(GetPixel(dc,r.right-1,0)==COLOR_TOOLBAR_BORDER &&
                                   GetPixel(dc,r.right-1,cy)==COLOR_WHITE,
                                   "Save joins its dropdown without an inner rounded edge");
            int corner=right?r.right-1:0;
            check(GetPixel(dc,corner,0)==RGB(255,255,255),"split button outer corner blends into toolbar");
            if(button==gEnvironment||button==gSaveMore){
                int cx=button==gEnvironment?r.right-px(10):r.right/2;
                bool symmetric=true,visible=false;
                for(int y=cy-px(4);y<=cy+px(4);++y){
                    COLORREF tip=GetPixel(dc,cx-px(4),y);
                    visible|=tip!=GetPixel(dc,cx-px(5),y);
                    symmetric&=tip==GetPixel(dc,cx+px(4),y);
                }
                check(symmetric&&visible,"dropdown chevron has two complete matching tips");
            }
            SelectObject(dc,previous);DeleteObject(surface);DeleteDC(dc);ReleaseDC(button,screenDc);
        }
        DWORD start=0,end=0;SendMessageW(gUrl,EM_GETSEL,(WPARAM)&start,(LPARAM)&end);
        check(textOf(gUrl)==beforeResize&&request->url=="https://example.invalid/接口"&&start==selectedStart&&end==selectedEnd,
              "toolbar relayout preserves the native URL text and selection");
        gData.environmentHosts.emplace("Development","https://dev.test");
        showEnvironmentMenu();
        RECT popup{};GetWindowRect(gToolbarList,&popup);
        check(popup.right-popup.left>=manage.right-environment.left&&popup.right-popup.left<=px(210),
              "short environment names use a compact selector-width menu at every DPI");
        auto environmentRowHeight=SendMessageW(gToolbarList,LB_GETITEMHEIGHT,1,0);
        SendMessageW(gToolbarList,LB_SETCURSEL,1,0);
        SendMessageW(gToolbarList,WM_KEYDOWN,VK_RETURN,0);
        check(!gToolbarList&&gData.activeEnvironment=="Development","environment popup selects the highlighted host with Enter");
        gData.environmentHosts.clear();gData.activeEnvironment.clear();refreshEnvironmentButton();
        check(environment.bottom-environment.top==px(34)&&manage.top==environment.top&&manage.bottom==environment.bottom&&
              environmentRowHeight==px(34)&&fontTextHeight(gEnvironment,gEntryTypeFont)<fontTextHeight(gEnvironment,gUiFont),
              "environment toolbar and dropdown scale with a smaller badge font and single-line environment names");
        check(send.left>=frame.right&&send.left-frame.right<=px(16)&&send.right<=save.left&&
              save.top==send.top&&more.top==send.top&&save.right==more.left&&environment.right==manage.left&&
              environment.top>=tabs.top&&environment.bottom<=tabs.bottom,
              "environment selector occupies the tab strip and Save follows Send at every DPI");
        RECT editClient{},format{};GetClientRect(gUrl,&editClient);SendMessageW(gUrl,EM_GETRECT,0,(LPARAM)&format);
        check(format.left>=0&&format.right<=editClient.right&&format.top>=0&&format.bottom<=editClient.bottom&&
              format.right>format.left&&format.bottom-format.top>=fontTextHeight(gUrl,gCodeFont),
              "the native URL text rectangle fits its editor without clipping at every DPI");

    }
    gData.sidebarWidth=originalSidebar;SendMessageW(gWindow,WM_DPICHANGED,MAKEWPARAM(originalDpi,originalDpi),(LPARAM)&originalWindow);
    selectRequestMethod(originalMethod.c_str());originalContent.apply(*request);loadEditor();updateDirtyStatus();
    check(RequestContent::from(*request)==originalContent&&textOf(gUrl)==originalUrl,
          "request toolbar checks restore the original request fixture");
}
static CHARFORMAT2W responseFormatAt(size_t position) {
    DWORD start=0,end=0;POINT scroll{};SendMessageW(gResponseBody,EM_GETSEL,(WPARAM)&start,(LPARAM)&end);SendMessageW(gResponseBody,EM_GETSCROLLPOS,0,(LPARAM)&scroll);
    SendMessageW(gResponseBody,WM_SETREDRAW,FALSE,0);CHARFORMAT2W format{};format.cbSize=sizeof(format);
    SendMessageW(gResponseBody,EM_SETSEL,(WPARAM)position,(LPARAM)(position+1));
    SendMessageW(gResponseBody,EM_GETCHARFORMAT,SCF_SELECTION,(LPARAM)&format);
    SendMessageW(gResponseBody,EM_SETSEL,start,end);SendMessageW(gResponseBody,EM_SETSCROLLPOS,0,(LPARAM)&scroll);SendMessageW(gResponseBody,WM_SETREDRAW,TRUE,0);return format;
}
static bool hasAutomaticBackground(const CHARFORMAT2W& format) {
    return !(format.dwMask&CFM_BACKCOLOR)||(format.dwEffects&CFE_AUTOBACKCOLOR);
}
static void responseSelection(DWORD& start,DWORD& end) {
    SendMessageW(gResponseBody,EM_GETSEL,(WPARAM)&start,(LPARAM)&end);
}
static bool uniformLineSpacing(HWND editor,int lines) {
    LONG previous=0,spacing=0;
    for(int line=0;line<lines;++line){
        const auto index=SendMessageW(editor,EM_LINEINDEX,line,0);
        if(index<0)return false;
        POINTL point{};
        SendMessageW(editor,EM_POSFROMCHAR,(WPARAM)&point,index);
        const LONG delta=point.y-previous;
        if(line==1)spacing=delta;
        if(line>1 && std::abs(delta-spacing)>1)return false;
        previous=point.y;
    }
    return spacing>0;
}
static bool responseMatchIsVisible(size_t position,size_t length) {
    RECT viewport{};SendMessageW(gResponseBody,EM_GETRECT,0,(LPARAM)&viewport);
    POINTL first{},last{};
    SendMessageW(gResponseBody,EM_POSFROMCHAR,(WPARAM)&first,(LPARAM)position);
    SendMessageW(gResponseBody,EM_POSFROMCHAR,(WPARAM)&last,(LPARAM)(position+length));
    return first.x>=viewport.left&&first.x<viewport.right&&first.y>=viewport.top&&first.y<viewport.bottom&&
           last.x>=viewport.left&&last.x<viewport.right&&last.y>=viewport.top&&last.y<viewport.bottom;
}
static void pressResponseFindEnter(bool previous) {
    BYTE originalKeys[256]{},keys[256]{};GetKeyboardState(originalKeys);for(int i=0;i<256;++i)keys[i]=originalKeys[i];
    if(previous)keys[VK_SHIFT]|=0x80;else keys[VK_SHIFT]&=0x7f;
    SetKeyboardState(keys);SendMessageW(gResponseFindEdit,WM_KEYDOWN,VK_RETURN,0);SetKeyboardState(originalKeys);
}
static LRESULT CALLBACK observeEditorWrites(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR data) {
    if(message==WM_SETTEXT)++*reinterpret_cast<int*>(data);
    return DefSubclassProc(h,message,w,l);
}
static void runResponseRefreshTests(const std::shared_ptr<TabState>& tab) {
    // Exercise the same pending and completion UI transitions without starting a network worker.
    int writes=0;
    SetWindowSubclass(gResponseBody,observeEditorWrites,72,(DWORD_PTR)&writes);
    DWORD start=0,end=0;responseSelection(start,end);
    POINT scroll{};SendMessageW(gResponseBody,EM_GETSCROLLPOS,0,(LPARAM)&scroll);
    const auto position=gResponseFindPosition;
    const auto status=textOf(gFindStatus);
    auto viewPreserved=[&]{
        DWORD a=0,b=0;responseSelection(a,b);
        POINT now{};SendMessageW(gResponseBody,EM_GETSCROLLPOS,0,(LPARAM)&now);
        return writes==0&&a==start&&b==end&&now.x==scroll.x&&now.y==scroll.y&&
               gResponseFindVisible&&gResponseFindPosition==position&&textOf(gFindStatus)==status;
    };
    showPendingRequest(*tab);
    check(viewPreserved()&&textOf(gSummary).find(L"请求中")==0&&IsWindowEnabled(gCancel),
          "starting a request keeps the previous response and search viewport intact");
    cancelCurrent();finish(tab,false,true);
    check(viewPreserved()&&textOf(gSummary).find(L"已取消")==0,
          "cancellation updates the status without replacing the selected response");
    const auto previousBody=tab->responseBody;
    const auto previousSummary=tab->responseSummary;
    showPendingRequest(*tab);cancelCurrent();finish(tab,true,false,201);
    check(!tab->sending && tab->oldResponse && viewPreserved() && textOf(gSummary).find(L"已取消")==0 &&
          tab->responseBody.sameSnapshot(previousBody) && tab->responseSummary==previousSummary,
          "cancellation wins even if the queued HTTP result reports success");
    showPendingRequest(*tab);finish(tab,false);
    check(viewPreserved()&&textOf(gValidation)==L"模拟连接失败"&&textOf(gSummary).find(L"正在显示上次响应")!=wstring::npos,
          "network errors preserve the response selection, scroll and match count");
    showPendingRequest(*tab);finish(tab,true,false,500);
    RemoveWindowSubclass(gResponseBody,observeEditorWrites,72);
    check(writes==1&&responseText()==L"{\"new\":true}"&&textOf(gFindStatus)==L"未找到"&&textOf(gValidation).empty(),
          "a new HTTP error response replaces the body once and refreshes the search results");
}
static void runLargeResponseFindTests(const std::shared_ptr<TabState>& tab) {
    if(gResponseFindVisible)SendMessageW(gResponseFindClose,BM_CLICK,0,0);
    tab->rawView = false;
    tab->responseBody = ResponseBody("Compact\r\nview", "Compact\r\nview");
    showResponsePage();
    check(!gResponseSearch.indexed() && responseText() == L"Compact\rview",
          "compact response renders in formatted mode without creating a search index");
    const wstring longQuery(300,L'x');tab->rawView=true;tab->responseBody=ResponseBody(toUtf8(L"\""+longQuery+L"\""));showResponsePage();
    SendMessageW(gResponseBody,EM_SETSEL,1,301);SetFocus(gResponseBody);
    BYTE originalKeys[256]{},ctrlKeys[256]{};GetKeyboardState(originalKeys);for(int i=0;i<256;++i)ctrlKeys[i]=originalKeys[i];ctrlKeys[VK_CONTROL]|=0x80;
    SetKeyboardState(ctrlKeys);SendMessageW(gResponseBody,WM_KEYDOWN,'F',0);SetKeyboardState(originalKeys);
    DWORD start=0,end=0;responseSelection(start,end);
    check(textOf(gResponseFindEdit)==longQuery&&textOf(gFindStatus)==L"1 / 1"&&start==1&&end==301,
          "Ctrl+F seeds and finds an arbitrary long single-line response selection");
    check(gResponseSearch.indexed(), "first visible search builds an index");
    SendMessageW(gResponseFindClose,BM_CLICK,0,0);
    check(!gResponseSearch.indexed() && gResponseSearch.matches().empty(),
          "closing search releases the index and match list");

    std::string raw="[";for(int i=0;i<180;++i){if(i)raw+=",";raw+="\"scroll-hit\"";}raw+="]";
    tab->rawView=false;tab->responseBody=testJsonResponse(raw);showResponsePage();const auto rendered=responseText();
    const size_t first=rendered.find(L"scroll-hit"),last=rendered.rfind(L"scroll-hit"),previous=rendered.rfind(L"scroll-hit",last-1);
    SetFocus(gResponseFind);SendMessageW(gResponseFind,BM_CLICK,0,0);SetFocus(gResponseFindEdit);setText(gResponseFindEdit,L"scroll-hit");responseSelection(start,end);
    check(textOf(gFindStatus)==L"1 / 180"&&start==first&&end==first+10,"long response search counts every match while selecting the first");
    const auto offscreen=responseFormatAt(last);check(hasAutomaticBackground(offscreen),"an offscreen response match is not eagerly formatted");
    check(!responseMatchIsVisible(last,10),"the final response match starts outside the viewport");
    pressResponseFindEnter(true);SendMessageW(gResponseBody,WM_PAINT,0,0);
    check(responseMatchIsVisible(last,10),"previous search scrolls an offscreen final match into view while the query keeps focus");
    check(GetFocus()==gResponseFindEdit,"scrolling to a response match keeps keyboard focus in the query");
    pressResponseFindEnter(false);SendMessageW(gResponseBody,WM_PAINT,0,0);
    check(responseMatchIsVisible(first,10),"next search wraps and scrolls back to the first match");
    SendMessageW(gResponseBody,EM_SETSEL,(WPARAM)first,(LPARAM)(first+10));
    const int lineCount=(int)SendMessageW(gResponseBody,EM_GETLINECOUNT,0,0);SendMessageW(gResponseBody,EM_LINESCROLL,0,lineCount-5);
    // The fixture window is hidden, so RedrawWindow does not dispatch WM_PAINT.
    // Exercise its real paint handler explicitly after moving the viewport.
    SendMessageW(gResponseBody,WM_PAINT,0,0);
    const auto visibleLast=responseFormatAt(last);check(!hasAutomaticBackground(visibleLast),"scrolling and repainting applies the match background when an offscreen result becomes visible");
    SendMessageW(gResponseBody,EM_SETSEL,(WPARAM)first,(LPARAM)(first+10));pressResponseFindEnter(true);SendMessageW(gResponseBody,WM_PAINT,0,0);responseSelection(start,end);
    const auto currentLast=responseFormatAt(last),visiblePrevious=responseFormatAt(previous);
    check(start==last&&end==last+10&&textOf(gFindStatus).find(L"180 / 180")!=wstring::npos,"previous navigation wraps to the final match in a long response");
    check(!hasAutomaticBackground(currentLast)&&!hasAutomaticBackground(visiblePrevious)&&currentLast.crBackColor!=visiblePrevious.crBackColor,
          "the newly current visible match is stronger than neighboring visible matches");
    SendMessageW(gResponseFindClose,BM_CLICK,0,0);
    tab->selectionStart=tab->selectionEnd=0;tab->responseScroll={};tab->firstVisibleLine=tab->horizontalScroll=0;

    raw="raw-hit\n";for(int i=0;i<180;++i)raw+=std::string(600,'x')+"\n";raw+="raw-hit tail-only";
    tab->rawView=true;tab->responseBody=ResponseBody(raw);showResponsePage();
    const auto rawRendered=responseText();const size_t rawLast=rawRendered.rfind(L"raw-hit"),tail=rawRendered.find(L"tail-only");
    SetFocus(gResponseFind);SendMessageW(gResponseFind,BM_CLICK,0,0);SetFocus(gResponseFindEdit);
    check(!responseMatchIsVisible(tail,9),"the unique raw response match starts below the viewport beyond 64K characters");
    setText(gResponseFindEdit,L"tail-only");SendMessageW(gResponseBody,WM_PAINT,0,0);
    check(responseMatchIsVisible(tail,9)&&GetFocus()==gResponseFindEdit,"typing a query scrolls its offscreen first result into view without taking focus");
    setText(gResponseFindEdit,L"raw-hit");SendMessageW(gResponseBody,WM_PAINT,0,0);
    check(responseMatchIsVisible(0,7),"changing a query scrolls from the bottom back to its first result");
    SetFocus(gResponseFindNext);SendMessageW(gResponseFindNext,BM_CLICK,0,0);SendMessageW(gResponseBody,WM_PAINT,0,0);
    check(responseMatchIsVisible(rawLast,7)&&GetFocus()==gResponseFindNext,"the next button reveals a distant match without taking keyboard focus");
    runResponseRefreshTests(tab);
    SendMessageW(gResponseFindClose,BM_CLICK,0,0);
    tab->selectionStart=tab->selectionEnd=0;tab->responseScroll={};tab->firstVisibleLine=tab->horizontalScroll=0;

    tab->responseBody=ResponseBody("raw-hit "+std::string(600,'x')+" raw-hit tail-only");showResponsePage();
    const auto wideRendered=responseText();const size_t wideLast=wideRendered.rfind(L"raw-hit"),wideTail=wideRendered.find(L"tail-only");
    SetFocus(gResponseFind);SendMessageW(gResponseFind,BM_CLICK,0,0);SetFocus(gResponseFindEdit);setText(gResponseFindEdit,L"raw-hit");
    check(!responseMatchIsVisible(wideLast,7),"a long raw line has a match outside the horizontal viewport");
    pressResponseFindEnter(false);SendMessageW(gResponseBody,WM_PAINT,0,0);
    check(responseMatchIsVisible(wideLast,7),"next search horizontally scrolls a long raw line to its current match");
    pressResponseFindEnter(true);SendMessageW(gResponseBody,WM_PAINT,0,0);
    check(responseMatchIsVisible(0,7),"previous search scrolls a long raw line back to its first match");
    setText(gResponseFindEdit,L"tail-only");SendMessageW(gResponseBody,WM_PAINT,0,0);
    check(responseMatchIsVisible(wideTail,9),"typing a query horizontally reveals its offscreen first result");
    tab->responseBody = ResponseBody(std::string(1024, 'x'));
    showResponsePage();
    setText(gResponseFindEdit, L"xx");
    pressResponseFindEnter(false);
    const auto before = responseFormatAt(0), active = responseFormatAt(2), after = responseFormatAt(4);
    check(textOf(gFindStatus) == L"2 / 512" && !hasAutomaticBackground(before) &&
          !hasAutomaticBackground(active) && before.crBackColor == after.crBackColor &&
          before.crBackColor != active.crBackColor,
          "adjacent dense hits are painted as runs split at the active match");
    SendMessageW(gResponseFindClose,BM_CLICK,0,0);
    check(hasAutomaticBackground(responseFormatAt(0)) && hasAutomaticBackground(responseFormatAt(4)),
          "closing a dense search clears both sides of the active range");
    tab->selectionStart=tab->selectionEnd=0;tab->responseScroll={};tab->firstVisibleLine=tab->horizontalScroll=0;
}
static LRESULT CALLBACK countBodyReads(HWND,UINT,WPARAM,LPARAM,UINT_PTR,DWORD_PTR);
static LRESULT CALLBACK countStyleWrites(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR data){
    if(message==EM_SETCHARFORMAT || message==EM_SETPARAFORMAT)++*reinterpret_cast<int*>(data);
    return DefSubclassProc(h,message,w,l);
}
static void runResponseDisplayTests(const std::shared_ptr<TabState>& tab) {
    tab->rawView=false;
    tab->responseBody=ResponseBody(string("A\0B",3));
    showResponsePage();
    gResponseSearch.search(gResponseBody,true,L"B");
    check(responseText()==L"A\u2400B" && gResponseSearch.matches().size()==1 &&
          gResponseSearch.matches().front()==2 && tab->responseBody.raw()==string("A\0B",3),
          "NUL is visible and searchable text after it retains its offset and original bytes");

    // Same retained prefix, with and without another byte on the wire. The
    // HTTP tests cover the actual 5 MiB limit. Here we exercise the view cache.
    string raw(2*RESPONSE_CHUNK,'x');
    raw.push_back('\0');
    raw+="tail";
    const wstring visible=wstring(2*RESPONSE_CHUNK,L'x')+L"\u2400tail";
    const wstring formatted=visible+L"\r\r[响应超过 5 MB，内容已截断]";
    auto receive=[&](bool truncated) {
        auto done=new HttpCompletion();
        done->tab=tab;
        done->result.transportSuccess=true;
        done->result.statusCode=200;
        done->result.rawBody=raw;
        done->result.truncated=truncated;
        SendMessageW(gWindow,WM_HTTP_DONE,(WPARAM)done,0);
    };
    receive(true);
    check(!gResponseView.pendingText.empty() && responseText()==formatted &&
          tab->responseBody.residentBytes()==raw.size() && tab->responseBody.raw()==raw,
          "a compact response renders the notice after a late NUL without retaining a second body");
    tab->rawView=true;showResponsePage();
    check(responseText()==visible,"raw mode omits the truncation notice even with a cached plain view");
    tab->rawView=false;showResponsePage();
    check(responseText()==formatted,"switching back restores exactly one notice");
    gResponseSearch.search(gResponseBody,true,L"已截断");
    check(gResponseSearch.matches().size()==1,"the injected notice is searchable in formatted mode");
    gResponsePage=1;showResponsePage();
    receive(false);
    gResponsePage=0;showResponsePage();
    gResponseSearch.search(gResponseBody,true,L"已截断");
    check(responseText()==visible && gResponseSearch.matches().empty(),
          "an equal complete prefix received on Headers removes the old notice and search hit");
    receive(true);
    check(responseText()==formatted,"an identical prefix can become truncated on the next send");
    finish(tab,false,true);
    tab->responseBody=ResponseBody::deferred([&](string& bytes,string&) {bytes=raw;return true;});
    showResponsePage();
    waitForReads();
    check(responseText()==formatted,"a saved compact body keeps its notice after cancellation and reload");
    tab->responseBody=ResponseBody(raw,raw+ResponseTruncationNotice);
    showResponsePage();
    check(responseText()==formatted,"an older saved formatted body never gets a second notice");
    finish(tab,true);
}
static void runProgressiveResponseTests(const std::shared_ptr<TabState>& tab,ApiRequest* otherRequest) {
    // Deliberately place a CRLF and a surrogate pair across consecutive batches.
    wstring pretty=L"[\r\n";
    for(int i=0;i<80;++i)pretty+=L"  \"item\",\r\n";
    pretty.resize(RESPONSE_CHUNK-1,L' ');
    pretty+=L"\r\n  \"";
    pretty.resize(2*RESPONSE_CHUNK,L'x');
    pretty+=L"🚀中文\",\r\n  \"tail-only\"\r\n]";
    auto expected=pretty;
    expected.erase(std::remove(expected.begin(),expected.end(),L'\n'),expected.end());
    const string raw="[\""+string(3*RESPONSE_CHUNK,'r')+"\",\"tail-only\"]";
    int loads=0;
    tab->rawView=false;
    tab->responseBody=ResponseBody::deferred([&](string& original,string& formatted){
        ++loads;original=raw;formatted=toUtf8(pretty);return true;
    });
    showResponsePage();
    waitForReads();
    const auto formattedEditor=gResponseBody;
    check(gResponseView.rendered==RESPONSE_CHUNK+1 && responseRange(0,8)==expected.substr(0,8),
          "the first response batch displays immediately and includes a complete CRLF");
    gResponsePage=1;showResponsePage();gResponsePage=0;showResponsePage();
    SendMessageW(gResponseBody,EM_SETSEL,5,9);
    SendMessageW(gResponseBody,EM_LINESCROLL,0,4);
    POINT scroll{},after{};
    SendMessageW(gResponseBody,EM_GETSCROLLPOS,0,(LPARAM)&scroll);
    appendResponseChunk();
    check(gResponseView.rendered==2*RESPONSE_CHUNK+2 && loads==1,
          "returning from headers resumes a partial response without splitting a surrogate pair");
    appendResponseChunk();
    SendMessageW(gResponseBody,EM_GETSCROLLPOS,0,(LPARAM)&after);
    DWORD start=0,end=0;responseSelection(start,end);
    check(gResponseView.pendingText.empty() && responseText()==expected && start==5 && end==9 &&
          scroll.y>0 && scroll.y==after.y && (GetWindowLongW(gResponseBody,GWL_STYLE)&ES_READONLY),
          "appending a response preserves text, selection, scroll position and read-only state");

    int writes=0;
    SetWindowSubclass(formattedEditor,observeEditorWrites,73,(DWORD_PTR)&writes);
    tab->rawView=true;showResponsePage();
    auto rawEditor=gResponseBody;
    const bool loading=rawEditor!=formattedEditor && !gResponseView.pendingText.empty();
    SendMessageW(gResponseBody,EM_SETSEL,0,-1);
    responseSelection(start,end);
    check(loading && gResponseView.pendingText.empty() && !start && end>=raw.size() && responseText()==toWide(raw),
          "Select All before idle includes the complete raw document");
    tab->rawView=false;showResponsePage();
    check(gResponseBody==formattedEditor && gCachedEditor==rawEditor && loads==1 && !writes,
          "switching between large modes reuses both editors and a single deferred read");
    SetFocus(gResponseFind);showResponseFind(true);
    setText(gResponseFindEdit,L"item");refreshResponseFind(true);
    check(gResponseSearch.matches().size()==80 && !hasAutomaticBackground(responseFormatAt(5)),
          "the formatted mode has its own search offsets");
    tab->rawView=true;gResponseFindPosition=wstring::npos;showResponsePage();
    check(gResponseBody==rawEditor && gResponseSearch.matches().empty() && !gCachedView.search.indexed(),
          "switching modes clears cached highlights and searches the raw representation");
    showResponseFind(false);
    tab->rawView=false;showResponsePage();
    check(hasAutomaticBackground(responseFormatAt(5)) && !gResponseSearch.indexed(),
          "closing search in the other mode leaves no stale highlights");

    auto replay=new HttpCompletion();
    replay->tab=tab;replay->result.transportSuccess=true;replay->result.statusCode=202;
    replay->result.headers={{true,"X-New","yes"}};
    replay->result.rawBody=raw;replay->result.prettyBody=toUtf8(pretty);
    SendMessageW(gWindow,WM_HTTP_DONE,(WPARAM)replay,0);
    RemoveWindowSubclass(formattedEditor,observeEditorWrites,73);
    check(loads==1 && !writes && tab->statusCode==202 && tab->responseHeaders.size()==1 &&
          tab->responseHeaders.front().key=="X-New" && gResponseView.matches(tab) &&
          gResponseBody==formattedEditor && gCachedEditor==rawEditor && !tab->responseBody.pending(),
          "an identical HTTP body reuses both views while replacing headers, status and the saved reader");

    tab->responseBody=ResponseBody(raw);showResponsePage();
    check(!gResponseView.pendingText.empty(),"a changed response starts a fresh progressive render");
    openRequest(otherRequest);
    appendResponseChunk();
    check(gResponseView.pendingText.empty() && gResponseView.owner.lock()==selectedTab() &&
          responseText()!=toWide(raw),"switching tabs discards unfinished text before the next idle pass");
    openRequest(tab->request,tab->requestCase);
    gResponseFindQuery.clear();setText(gResponseFindEdit,L"");
    SetFocus(gResponseFind);showResponseFind(true);
    setText(gResponseFindEdit,L"intermediate");
    SendMessageW(gWindow,WM_TIMER,RESPONSE_FIND_TIMER,0);
    check(gFindPending && !gResponseView.pendingText.empty() && !gResponseSearch.indexed(),
          "automatic find leaves unfinished text for the idle loop");
    setText(gResponseFindEdit,L"TAIL-only");
    pressResponseFindEnter(false);
    check(gResponseView.pendingText.empty() && gResponseSearch.matches().size()==1 &&
          gResponseFindPosition==raw.find("tail-only"),"searching during load reaches the final batch");
    showResponseFind(false);
    tab->selectionStart=tab->selectionEnd=0;tab->responseScroll={};
    int plainWrites=0;
    SetWindowSubclass(gResponseBody,observeEditorWrites,73,(DWORD_PTR)&plainWrites);
    tab->rawView=true;showResponsePage();tab->rawView=false;showResponsePage();
    RemoveWindowSubclass(gResponseBody,observeEditorWrites,73);
    check(!plainWrites && !gCachedEditor && responseText()==toWide(raw),
          "identical unstyled representations share one editor across mode changes");

    // The wire limit does not apply to indentation. Ensure TOM appends still
    // reach the end of a response longer than five million editor positions.
    string nested(1650,'[');
    nested+="\"deep-tail\"";
    nested.append(1650,']');
    tab->responseBody=ResponseBody(nested,formatJsonResponse(nested));
    showResponsePage();
    const bool started=!gResponseView.pendingText.empty();
    while(!gResponseView.pendingText.empty())appendResponseChunk();
    auto expanded=toWide(tab->responseBody.formatted());
    expanded.erase(std::remove(expanded.begin(),expanded.end(),L'\n'),expanded.end());
    check(started && expanded.size()>5*1024*1024 && responseText()==expanded,
          "a deeply indented JSON response retains all closing brackets beyond the wire limit");
    tab->responseBody=ResponseBody(raw+" ");showResponsePage();
    gResponsePage=1;showResponsePage();
    finish(tab,true);
    check(gResponseView.pendingText.empty() && !gResponseView.body.residentBytes(),
          "a new response on Headers releases an obsolete partial render immediately");
    gResponsePage=0;showResponsePage();
    check(!gCachedEditor && gResponseView.pendingText.empty() && responseText().find(L"new")!=wstring::npos,
          "a response replaced on Headers cannot resume its old body or cached mode");
}
static void runResponseFindTests(const std::shared_ptr<TabState>& tab,ApiRequest* request,ApiRequestCase* requestCase,ApiRequest* otherRequest) {
    runResponseDisplayTests(tab);
    runProgressiveResponseTests(tab,otherRequest);
    tab->rawView=false;
    std::string dense="[\r\n  {\"id\": 123, \"name\": \"中文\"},\r\n";
    for(int i=0;i<5000;++i)dense+="  {\"id\": 123, \"active\": true},\r\n";
    dense+="  \"tail-only\"\r\n]";
    tab->responseBody=ResponseBody(dense);
    const auto begin=GetTickCount64();
    showResponsePage();
    const auto loaded=GetTickCount64();
    check(uniformLineSpacing(gResponseBody,4),"large unstyled responses keep Chinese and ASCII lines equally spaced");
    int writes=0;
    SetWindowSubclass(gResponseBody,observeEditorWrites,72,(DWORD_PTR)&writes);
    gResponsePage=1;showResponsePage();gResponsePage=0;showResponsePage();
    RemoveWindowSubclass(gResponseBody,observeEditorWrites,72);
    std::cout<<"Dense response load / headers round trip (ms): "<<loaded-begin<<" / "<<GetTickCount64()-loaded<<std::endl;
    check(!writes && responseText().find(L"tail-only")!=wstring::npos,
          "returning from headers keeps the large JSON response without rewriting it");
    int reads=0;
    SetWindowSubclass(gResponseBody,countBodyReads,91,(DWORD_PTR)&reads);
    POINTL hit{};
    SendMessageW(gResponseBody,EM_POSFROMCHAR,(WPARAM)&hit,6);
    SendMessageW(gResponseBody,WM_LBUTTONDBLCLK,MK_LBUTTON,MAKELPARAM(hit.x+1,hit.y+2));
    RemoveWindowSubclass(gResponseBody,countBodyReads,91);
    DWORD from=0,to=0;responseSelection(from,to);
    check(!reads && responseText().substr(from,to-from)==L"id","double click on a large JSON key reads only its line");
    auto editor=gResponseBody;
    SetWindowSubclass(editor,observeEditorWrites,72,(DWORD_PTR)&writes);
    const auto switchStart=GetTickCount64();
    openRequest(otherRequest);
    check(gResponseBody!=editor && !(GetWindowLongPtrW(editor,GWL_STYLE)&WS_VISIBLE),
          "a large response stays hidden when switching tabs");
    openRequest(request,requestCase);
    RemoveWindowSubclass(editor,observeEditorWrites,72);
    std::cout<<"Dense response request tab round trip (ms): "<<GetTickCount64()-switchStart<<std::endl;
    responseSelection(from,to);
    check(gResponseBody==editor && !writes && responseText().substr(from,to-from)==L"id",
          "returning to a large response reuses its native editor and selection without rewriting text");
    gResponsePage=1;showResponsePage();
    tab->responseBody=ResponseBody(std::string(1024*1024,'x')+"unique-tail");
    showResponsePage();gResponsePage=0;showResponsePage();
    check(responseText().find(L"unique-tail")==1024*1024,"new megabyte response received on headers replaces cached text");
    gResponseSearch.search(gResponseBody,gRichEditModule!=nullptr,L"unique-tail");
    check(gResponseSearch.matches().size()==1 && gResponseSearch.matches().front()==1024*1024,
          "full response search finds the final value beyond one megabyte");
    tab->responseBody=ResponseBody("first-hit second-hit\n"+std::string(300*1024,'z'));
    showResponsePage();
    SetFocus(gResponseFind);showResponseFind(true);
    setText(gResponseFindEdit,L"z");setText(gResponseFindEdit,L"second-hit");
    check(gFindPending && gResponseFindPosition==wstring::npos,"large searches defer intermediate keystrokes");
    while(!gResponseView.pendingText.empty())appendResponseChunk();
    SendMessageW(gWindow,WM_TIMER,RESPONSE_FIND_TIMER,0);
    check(!gFindPending && gResponseFindPosition==10 && textOf(gFindStatus)==L"1 / 1",
          "the delayed search selects only the final query");
    setText(gResponseFindEdit,L"first-hit");pressResponseFindEnter(false);
    check(!gFindPending && gResponseFindPosition==0,"Enter immediately resolves a pending query");
    setText(gResponseFindEdit,L"stale");showResponseFind(false);
    SendMessageW(gWindow,WM_TIMER,RESPONSE_FIND_TIMER,0);
    check(!gFindPending && !gResponseSearch.indexed(),"a late timer cannot reopen a closed search");
    tab->rawView=false;tab->responseBody=testJsonResponse("{\"match\":\"match\",\"other\":\"match\"}");showResponsePage();
    const auto rendered=responseText();
    const size_t first=rendered.find(L"match"),second=rendered.find(L"match",first+1),third=rendered.find(L"match",second+1),other=rendered.find(L"other");
    check(first!=wstring::npos&&second!=wstring::npos&&third!=wstring::npos&&rendered.find(L"match",third+1)==wstring::npos,"response-search fixture has three hand-checked matches");

    if(gResponseFindVisible)SendMessageW(gResponseFindClose,BM_CLICK,0,0);
    SendMessageW(gResponseBody,EM_SETSEL,(WPARAM)other,(LPARAM)(other+5));SetFocus(gResponseBody);
    BYTE originalCtrlKeys[256]{},ctrlKeys[256]{};GetKeyboardState(originalCtrlKeys);std::copy(std::begin(originalCtrlKeys),std::end(originalCtrlKeys),std::begin(ctrlKeys));ctrlKeys[VK_CONTROL]|=0x80;
    SetKeyboardState(ctrlKeys);SendMessageW(gResponseBody,WM_KEYDOWN,'F',0);SetKeyboardState(originalCtrlKeys);
    DWORD start=0,end=0;responseSelection(start,end);
    check(textOf(gResponseFindEdit)==L"other"&&textOf(gFindStatus)==L"1 / 1"&&start==other&&end==other+5,"Ctrl+F seeds the focused response selection and immediately finds it");
    SendMessageW(gResponseFindClose,BM_CLICK,0,0);
    responseSelection(start,end);check(start==other&&end==other+5,"closing response search retains the selected text for copying");

    SetFocus(gResponseFind);SendMessageW(gResponseFind,BM_CLICK,0,0);SetFocus(gResponseFindEdit);setText(gResponseFindEdit,L"match");
    responseSelection(start,end);
    check(start==first&&end==first+5&&textOf(gFindStatus)==L"1 / 3","typing a visible response query immediately selects the first match and reports 1 / N");
    check(IsWindowEnabled(gResponseFindPrev)&&IsWindowEnabled(gResponseFindNext),"response-search arrows enable when matches exist");

    auto firstFormat=responseFormatAt(first),secondFormat=responseFormatAt(second),thirdFormat=responseFormatAt(third);
    const auto pale=[](COLORREF color){return GetRValue(color)+GetGValue(color)+GetBValue(color)>450;};
    check((firstFormat.dwMask&CFM_BACKCOLOR)&&(secondFormat.dwMask&CFM_BACKCOLOR)&&(thirdFormat.dwMask&CFM_BACKCOLOR)&&
          !(firstFormat.dwEffects&CFE_AUTOBACKCOLOR)&&!(secondFormat.dwEffects&CFE_AUTOBACKCOLOR)&&!(thirdFormat.dwEffects&CFE_AUTOBACKCOLOR)&&
          pale(firstFormat.crBackColor)&&pale(secondFormat.crBackColor)&&pale(thirdFormat.crBackColor)&&
          secondFormat.crBackColor==thirdFormat.crBackColor&&firstFormat.crBackColor!=secondFormat.crBackColor,
          "all visible matches have a pale background and the current match is stronger");
    check(firstFormat.crTextColor==RGB(29,78,160)&&(firstFormat.dwEffects&CFE_BOLD)&&
          secondFormat.crTextColor==RGB(21,128,61)&&!(secondFormat.dwEffects&CFE_BOLD),
          "response-search backgrounds preserve JSON foreground colors and bold keys");
    SendMessageW(gResponseBody,EM_SETSEL,(WPARAM)first,(LPARAM)(first+5));

    pressResponseFindEnter(false);responseSelection(start,end);
    check(start==second&&end==second+5&&textOf(gFindStatus)==L"2 / 3","Enter advances to the next response match");
    pressResponseFindEnter(true);responseSelection(start,end);
    check(start==first&&end==first+5&&textOf(gFindStatus).find(L"1 / 3")!=wstring::npos,"Shift+Enter moves to the previous response match");
    pressResponseFindEnter(true);responseSelection(start,end);
    check(start==third&&end==third+5,"previous-match navigation wraps without replacing the compact count with prose");

    openRequest(otherRequest);openRequest(request,requestCase);responseSelection(start,end);
    check(gResponseFindVisible&&textOf(gResponseFindEdit)==L"match"&&textOf(gFindStatus).find(L"3 / 3")!=wstring::npos&&start==third&&end==third+5,
          "each response tab restores its search query and current match");

    SetFocus(gResponseFindEdit);setText(gResponseFindEdit,L"missing");responseSelection(start,end);
    check(textOf(gFindStatus)==L"未找到"&&!IsWindowEnabled(gResponseFindPrev)&&!IsWindowEnabled(gResponseFindNext)&&start==third&&end==third+5,
          "a missing response query disables navigation without moving the response selection");
    setText(gResponseFindEdit,L"");responseSelection(start,end);
    check(!IsWindowEnabled(gResponseFindPrev)&&!IsWindowEnabled(gResponseFindNext)&&start==third&&end==third+5,
          "an empty response query disables navigation without moving the response selection");

    setText(gResponseFindEdit,L"match");SendMessageW(gResponseFindEdit,WM_KEYDOWN,VK_RETURN,0);responseSelection(start,end);
    const DWORD selectedStart=start,selectedEnd=end;
    SendMessageW(gResponseBody,EM_SETSEL,selectedStart,selectedEnd);SendMessageW(gResponseFindClose,BM_CLICK,0,0);responseSelection(start,end);
    const auto closedFirst=responseFormatAt(first),closedSecond=responseFormatAt(second),closedThird=responseFormatAt(third);
    check(start==selectedStart&&end==selectedEnd,"closing response search preserves the current response selection");
    check(hasAutomaticBackground(closedFirst)&&hasAutomaticBackground(closedSecond)&&hasAutomaticBackground(closedThird),
          "closing response search removes match backgrounds");
    check(closedSecond.crTextColor==RGB(21,128,61)&&!(closedSecond.dwEffects&CFE_BOLD),"closing search keeps JSON syntax formatting intact");

    for(UINT dpi:{96u,144u,192u}){
        // Ask for the widest supported sidebar: the layout clamps this request
        // to the maximum that still leaves the workspace usable at 980 DIPs.
        gData.sidebarWidth=420;
        RECT proposed{0,0,MulDiv(980,(int)dpi,96),MulDiv(640,(int)dpi,96)};
        SendMessageW(gWindow,WM_DPICHANGED,MAKEWPARAM(dpi,dpi),(LPARAM)&proposed);
        RECT closedBody=boundsInWindow(gResponseBody),toolbar=boundsInWindow(gResponseTabs),closedMode=boundsInWindow(gResponseMode),headersItem{};
        TabCtrl_GetItemRect(gResponseTabs,1,&headersItem);MapWindowPoints(gResponseTabs,gWindow,(POINT*)&headersItem,2);
        const int modeGap=closedMode.left-headersItem.right;
        check(modeGap>=0&&modeGap<=(closedMode.right-closedMode.left)/2,
              "response mode follows the Body and Headers items with a compact gap at 100/150/200 percent");
        SetFocus(gResponseMode);SendMessageW(gResponseFind,BM_CLICK,0,0);
        RECT openBody=boundsInWindow(gResponseBody),openMode=boundsInWindow(gResponseMode),find=boundsInWindow(gResponseFindPanel),client{};GetClientRect(gWindow,&client);
        check(EqualRect(&closedBody,&openBody),"opening inline response search does not shift body geometry at 100/150/200 percent");
        check(EqualRect(&closedMode,&openMode),"opening inline response search does not move the response mode at 100/150/200 percent");
        check(find.left>=openMode.right&&find.right>find.left,
              "inline response search opens to the right without overlapping the response mode at 100/150/200 percent");
        RECT duration=boundsInWindow(gSummary);
        check(duration.left>=openMode.right&&duration.right<=find.left&&duration.top>=toolbar.top&&duration.bottom<=toolbar.bottom,
              "response duration shares the tab row without overlapping search at 100/150/200 percent");
        check(find.top>=toolbar.top&&find.bottom<=toolbar.bottom&&find.left>=0&&find.right<=client.right&&find.right>find.left,
              "minimum-window response search stays compact inside the existing toolbar at 100/150/200 percent");
        check(textOf(gResponseFindEdit)==L"match","opening search outside the response body does not seed from an old body selection");
        SendMessageW(gResponseFindClose,BM_CLICK,0,0);
    }
}
struct TreeRedrawProbe {
    bool redrawEnabled=true;
    int resets=0,inserts=0,deletes=0,labels=0,redrawPauses=0;
};
static LRESULT CALLBACK observeTreeRedraw(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR data) {
    auto& probe=*(TreeRedrawProbe*)data;
    if(message==WM_SETREDRAW){
        probe.redrawEnabled=w!=FALSE;
        if(!probe.redrawEnabled)++probe.redrawPauses;
    }
    if(message==TVM_INSERTITEMW)++probe.inserts;
    if(message==TVM_SETITEMW && (((TVITEMW*)l)->mask&TVIF_TEXT))++probe.labels;
    if(message==TVM_DELETEITEM){
        if((HTREEITEM)l==TVI_ROOT)++probe.resets;
        else ++probe.deletes;
    }
    return DefSubclassProc(h,message,w,l);
}
static void runSidebarSearchTests() {
    auto& root=*gData.folders[0];
    auto nested=std::make_unique<ApiFolder>();nested->id="search-folder";nested->name="Billing archive";nested->expanded=false;
    auto request=std::make_unique<ApiRequest>();request->id="search-request";request->name="Billing upload";
    request->url="https://example.invalid/search-by-url";
    auto match=std::make_unique<ApiRequestCase>();match->id="search-case";match->name="Refund hidden-only";
    auto other=std::make_unique<ApiRequestCase>();other->id="search-other-case";other->name="Unrelated scenario";
    auto nestedPtr=nested.get();auto requestPtr=request.get();
    auto matchPtr=match.get();auto otherPtr=other.get();
    request->cases.push_back(std::move(match));request->cases.push_back(std::move(other));
    nested->requests.push_back(std::move(request));root.children.push_back(std::move(nested));
    auto duplicate=std::make_unique<ApiRequest>();duplicate->id="duplicate-search-name";duplicate->name=requestPtr->name;
    duplicate->method="POST";duplicate->url="https://example.invalid/refund?token=private";
    auto duplicatePtr=duplicate.get();nestedPtr->requests.push_back(std::move(duplicate));
    rebuildTree();
    TreeRedrawProbe probe;SetWindowSubclass(gTree,observeTreeRedraw,72,(DWORD_PTR)&probe);
    const auto initialFolderItem=findTreeValue(NodeRef::Kind::Folder,nestedPtr);
    HTREEITEM initialRequestItem=findTreeValue(NodeRef::Kind::Request,requestPtr);
    check(initialRequestItem&&!treeItemIsRevealed(initialRequestItem),
          "sidebar fixture request starts hidden inside a collapsed folder");

    setText(gSearch,L"Refund hidden-only");refreshSidebar();
    HTREEITEM folderItem=findTreeValue(NodeRef::Kind::Folder,nestedPtr);
    HTREEITEM requestItem=findTreeValue(NodeRef::Kind::Request,requestPtr);
    HTREEITEM caseItem=findTreeValue(NodeRef::Kind::Case,matchPtr);
    check(!probe.resets && !probe.inserts && folderItem==initialFolderItem && requestItem==initialRequestItem &&
          caseItem&&treeItemIsRevealed(caseItem)&&
          (TreeView_GetItemState(gTree,folderItem,TVIS_EXPANDED)&TVIS_EXPANDED)&&
          (TreeView_GetItemState(gTree,requestItem,TVIS_EXPANDED)&TVIS_EXPANDED),
          "searching a case name reveals its folder, request, and case");
    check(!findTreeValue(NodeRef::Kind::Case,otherPtr),"case search excludes unrelated cases");
    syncVisibleFolderExpansionState();
    check(!nestedPtr->expanded&&!gExpandedRequests.count(requestPtr->id),
          "search expansion does not overwrite the saved folder or request state");
    TreeView_Expand(gTree,folderItem,TVE_COLLAPSE);TreeView_Expand(gTree,folderItem,TVE_EXPAND);
    TreeView_Expand(gTree,requestItem,TVE_COLLAPSE);TreeView_Expand(gTree,requestItem,TVE_EXPAND);
    check(!nestedPtr->expanded&&!gExpandedRequests.count(requestPtr->id),
          "toggling search results does not replace the user's unfiltered expansion state");

    setText(gSearch,L"Billing upload");refreshSidebar();
    requestItem=findTreeValue(NodeRef::Kind::Request,requestPtr);
    check(!probe.resets && requestItem==initialRequestItem && treeItemIsRevealed(requestItem),
          "switching from case to request search reuses the matching branch");
    auto secondItem=findTreeValue(NodeRef::Kind::Request,duplicatePtr);
    TreeView_Expand(gTree,folderItem,TVE_COLLAPSE);
    probe={};
    setText(gSearch,L"billing upl");refreshSidebar();
    check(!probe.resets && !probe.deletes && !probe.inserts && !probe.labels && !treeItemIsRevealed(requestItem),
          "refining a filter with unchanged matches keeps manual collapse and leaves the rows untouched");
    TreeView_Expand(gTree,folderItem,TVE_EXPAND);
    wchar_t label[128]{};TVITEMW info{};info.hItem=secondItem;info.mask=TVIF_TEXT;info.pszText=label;info.cchTextMax=128;
    TreeView_GetItem(gTree,&info);
    check(wstring(label)==L"POST Billing upload  /refund","duplicate hits expose method and path without query values");
    duplicatePtr->url = "https://example.invalid/new-refund?hidden=1";
    gSidebar.markEdited(duplicatePtr);
    refreshSidebar();
    TreeView_GetItem(gTree, &info);
    check(findTreeRequest(duplicatePtr) == secondItem && findTreeRequest(requestPtr) == requestItem &&
          wstring(label) == L"POST Billing upload  /new-refund",
          "a matching URL change refreshes only its search hint, keeping row handles");
    duplicatePtr->name = "Other title";
    refreshRenamedNode(duplicatePtr);
    info.hItem = requestItem;
    TreeView_GetItem(gTree, &info);
    check(!findTreeRequest(duplicatePtr) && wstring(label) == L"GET Billing upload",
          "renaming a duplicate removes its row and the surviving request's obsolete path");
    duplicatePtr->name = requestPtr->name;
    refreshRenamedNode(duplicatePtr);
    secondItem = findTreeRequest(duplicatePtr);
    check(secondItem && TreeView_GetNextSibling(gTree, requestItem) == secondItem,
          "renaming a hidden request back inserts it at its original sibling position");
    auto previous=selectedTab();SetFocus(gSearch);
    SendMessageW(gSearch,WM_KEYDOWN,VK_DOWN,0);SendMessageW(gSearch,WM_KEYDOWN,VK_DOWN,0);
    check(TreeView_GetSelection(gTree)==secondItem&&selectedTab()==previous,"arrow keys highlight hits without opening them");
    SendMessageW(gSearch,WM_IME_STARTCOMPOSITION,0,0);SendMessageW(gSearch,WM_KEYDOWN,VK_RETURN,0);
    check(selectedTab()==previous,"IME confirmation does not open a search result");
    SendMessageW(gSearch,WM_IME_ENDCOMPOSITION,0,0);SendMessageW(gSearch,WM_KEYDOWN,VK_RETURN,0);
    check(selectedTab()&&selectedTab()->request==duplicatePtr,"Enter opens the highlighted duplicate");
    if(selectedTab() && selectedTab()!=previous)closeTab(gSelectedTab,false);
    SetFocus(gSearch);SendMessageW(gSearch,WM_KEYDOWN,VK_ESCAPE,0);
    info.hItem=initialRequestItem;
    check(textOf(gSearch).empty() && gRenderedSearch.empty() && !probe.resets &&
          findTreeRequest(requestPtr)==initialRequestItem && TreeView_GetItem(gTree,&info) &&
          wstring(label)==L"Billing upload" && !treeItemIsRevealed(initialRequestItem),
          "Escape restores the original label and collapsed folder without replacing a matching item");
    setText(gSearch,L"search-by-url");refreshSidebar();
    requestItem=findTreeValue(NodeRef::Kind::Request,requestPtr);
    check(requestItem==initialRequestItem && treeItemIsRevealed(requestItem) &&
          TreeView_GetItem(gTree,&info) && wstring(label)==L"GET Billing upload",
          "URL search updates the retained label and reveals the nested request");

    setText(gSearch,L"missing-search-result");refreshSidebar();
    check((GetWindowLongPtrW(gClearSearch,GWL_STYLE)&WS_VISIBLE)&&
          (GetWindowLongPtrW(gSearchEmpty,GWL_STYLE)&WS_VISIBLE)&&!TreeView_GetCount(gTree),
          "an unmatched filter shows an empty message and a clear button");
    const auto tabs = gTabs.size();
    SendMessageW(gWindow, WM_COMMAND, IDM_REQUEST_OPEN, 0);
    SendMessageW(gWindow, WM_COMMAND, IDM_REQUEST_DUPLICATE, 0);
    SendMessageW(gWindow, WM_COMMAND, IDM_CASE_DELETE, 0);
    check(!gTreeSelection && gTabs.size() == tabs && nestedPtr->requests.size() == 2,
          "stale popup commands after a filter change cannot target another node");
    SendMessageW(gClearSearch,BM_CLICK,0,0);
    check(textOf(gSearch).empty()&&!(GetWindowLongPtrW(gClearSearch,GWL_STYLE)&WS_VISIBLE)&&
          (GetWindowLongPtrW(gTree,GWL_STYLE)&WS_VISIBLE),"clear restores the sidebar tree");
    folderItem=findTreeValue(NodeRef::Kind::Folder,nestedPtr);
    requestItem=findTreeValue(NodeRef::Kind::Request,requestPtr);
    check(folderItem&&requestItem&&!treeItemIsRevealed(requestItem)&&!nestedPtr->expanded&&
          !gExpandedRequests.count(requestPtr->id),
          "clearing search restores the user's collapsed tree state");
    check(!probe.resets,"entering, changing and clearing an empty search never sends a tree reset");
    RemoveWindowSubclass(gTree,observeTreeRedraw,72);
    root.children.pop_back();rebuildTree();
}
static void runTreeExpansionTests(ApiRequest* request,ApiRequest* second) {
    auto folder=gData.folders[0].get();const int saves=saveCalls;
    auto folderItem=[&](){return findTreeValue(NodeRef::Kind::Folder,folder);};
    auto expanded=[](HTREEITEM item){return (TreeView_GetItemState(gTree,item,TVIS_EXPANDED)&TVIS_EXPANDED)!=0;};
    TreeRedrawProbe probe;SetWindowSubclass(gTree,observeTreeRedraw,72,(DWORD_PTR)&probe);

    openRequest(second);openRequest(request);auto active=selectedTab();
    // Match the sidebar's toggle message after initial tree construction has expanded the folder once.
    TreeView_Expand(gTree,folderItem(),TVE_TOGGLE);
    check(!expanded(folderItem())&&!folder->expanded,"collapsing an already-expanded folder immediately records its actual state");
    closeTab(1);
    check(gTabs.size()==1&&selectedTab()==active&&!expanded(folderItem()),
          "closing an inactive tab preserves the collapsed folder and active request");

    TreeView_Expand(gTree,folderItem(),TVE_EXPAND);openRequest(second);
    TreeView_Expand(gTree,folderItem(),TVE_COLLAPSE);closeTab(gSelectedTab);
    check(gTabs.size()==1&&selectedTab()==active&&!expanded(folderItem()),
          "closing the active tab does not expand the remaining request's folder");

    TreeView_Expand(gTree,folderItem(),TVE_EXPAND);
    auto requestItem=findTreeRequest(request);TreeView_Expand(gTree,requestItem,TVE_EXPAND);
    openRequest(request,request->cases[0].get());TreeView_Expand(gTree,requestItem,TVE_TOGGLE);
    check(!expanded(requestItem)&&!gExpandedRequests.count(request->id),
          "collapsing a request records its hidden case list after the first expansion");
    closeTab(0);
    check(gTabs.size()==1&&selectedTab()->requestCase==request->cases[0].get()&&!expanded(findTreeRequest(request)),
          "closing a request tab does not reopen the remaining case tab's collapsed parent");

    TreeView_Expand(gTree,folderItem(),TVE_COLLAPSE);closeTabRange(gSelectedTab,IDM_TAB_CLOSE_ALL);
    check(gTabs.empty()&&!expanded(folderItem())&&saveCalls==saves,
          "closing all tabs preserves folder collapse without saving the workspace");
    check(probe.resets==0,"closing clean active, inactive, and all tabs never clears the sidebar tree");
    RemoveWindowSubclass(gTree,observeTreeRedraw,72);
    TreeView_Expand(gTree,folderItem(),TVE_EXPAND);openRequest(request);
}
static void runRenameTreeTests(ApiRequest* anchor) {
    auto root=gData.folders.front().get();
    auto folder=createFolder(root,L"Original");
    folder->requests.push_back(cloneRequest(*root->requests.front()));
    auto request=folder->requests.front().get();
    auto item=request->cases.front().get();
    showInsertedRequest(*folder,*request);
    auto top=findTreeRequest(anchor);
    auto folderRow=findTreeValue(NodeRef::Kind::Folder,folder);
    auto requestRow=findTreeRequest(request);
    auto caseRow=findTreeValue(NodeRef::Kind::Case,item);
    TreeRedrawProbe probe;SetWindowSubclass(gTree,observeTreeRedraw,72,(DWORD_PTR)&probe);
    auto rename=[&](UINT command,const wchar_t* name){
        static const wchar_t* input;
        input=name;
        auto accept=[](HWND,UINT,UINT_PTR,DWORD){
            HWND dialog=GetLastActivePopup(gWindow);
            if(SetDlgItemTextW(dialog,IDC_PROMPT_EDIT,input))SendMessageW(dialog,WM_COMMAND,IDOK,0);
        };
        probe={};
        auto timer=SetTimer(nullptr,0,30,accept);
        if(!timer){check(false,"install rename dialog timer");return;}
        SendMessageW(gWindow,WM_COMMAND,command,0);
        KillTimer(nullptr,timer);
    };
    auto changedOnly=[&](HTREEITEM row,const wchar_t* name){
        wchar_t label[64]{};
        TVITEMW info{};info.hItem=row;info.mask=TVIF_TEXT;info.pszText=label;info.cchTextMax=64;
        return !probe.resets && !probe.deletes && !probe.inserts && !probe.redrawPauses && probe.labels==1 &&
               TreeView_GetItem(gTree,&info) && wstring(label)==name &&
               TreeView_GetSelection(gTree)==row && TreeView_GetFirstVisible(gTree)==top;
    };
    // The native selection can be above the viewport when the user presses F2.
    TreeView_SelectItem(gTree,folderRow);TreeView_Expand(gTree,folderRow,TVE_COLLAPSE);
    TreeView_SelectSetFirstVisible(gTree,top);
    rename(IDM_FOLDER_RENAME,L"Renamed folder");
    check(changedOnly(folderRow,L"Renamed folder") && !treeItemIsRevealed(requestRow),
          "renaming a collapsed folder updates its label without scrolling back to it");
    TreeView_Expand(gTree,folderRow,TVE_EXPAND);openRequest(request);
    TreeView_SelectSetFirstVisible(gTree,top);
    rename(IDM_REQUEST_RENAME,L"Renamed request");
    check(changedOnly(requestRow,L"Renamed request") && !treeItemIsRevealed(caseRow),
          "renaming a request retains its collapsed case list and the visible page");
    rename(IDM_REQUEST_RENAME,L"Renamed request");
    check(!probe.labels && !probe.resets && TreeView_GetFirstVisible(gTree)==top,
          "confirming an unchanged name leaves the tree untouched");
    TreeView_Expand(gTree,requestRow,TVE_EXPAND);openRequest(request,item);
    TreeView_SelectSetFirstVisible(gTree,top);
    rename(IDM_REQUEST_RENAME,L"scroll-case");
    check(changedOnly(caseRow,L"scroll-case") && treeItemIsRevealed(caseRow) &&
          selectedTab()->caseSnapshot->name=="scroll-case",
          "renaming a case updates its open tab and keeps the selection offscreen");

    setText(gSearch,L"scroll-");refreshSidebar();
    caseRow=findTreeValue(NodeRef::Kind::Case,item);
    auto next=TreeView_GetNextVisible(gTree,caseRow);
    selectTreeValue(NodeRef::Kind::Case,item);
    TreeView_SelectSetFirstVisible(gTree,next);
    rename(IDM_REQUEST_RENAME,L"scroll-case updated");
    check(!probe.resets && !probe.deletes && !probe.inserts && probe.labels==1 &&
          TreeView_GetSelection(gTree)==caseRow && TreeView_GetFirstVisible(gTree)==next,
          "a renamed search hit keeps its selected row without scrolling back to it");
    TreeView_SelectSetFirstVisible(gTree,caseRow);
    rename(IDM_REQUEST_RENAME,L"Other case");
    check(!probe.resets && !probe.inserts && !findTreeValue(NodeRef::Kind::Folder,folder) &&
          !gTreeSelection && !TreeView_GetSelection(gTree) && textOf(gSearch)==L"scroll-" &&
          next && TreeView_GetFirstVisible(gTree)==next,
          "renaming the first matching case out of the filter preserves the next visible hit");
    RemoveWindowSubclass(gTree,observeTreeRedraw,72);
    setText(gSearch,L"");refreshSidebar();
    deleteConfirmedFolder(folder);
}
static void runFolderTreeTests(ApiRequest* anchor) {
    auto folderRow=[](ApiFolder* folder){return findTreeValue(NodeRef::Kind::Folder,folder);};
    auto root=gData.folders.front().get();
    auto source=root->requests.front().get();
    auto sourceRow=findTreeRequest(source);
    auto top=findTreeRequest(anchor);
    const auto originalTab=selectedTab();
    const auto originalCount=TreeView_GetCount(gTree);
    TreeView_SelectSetFirstVisible(gTree,top);
    TreeRedrawProbe probe;SetWindowSubclass(gTree,observeTreeRedraw,72,(DWORD_PTR)&probe);
    auto branch=createFolder(root,L"Orders");
    auto request=createRequest(branch,L"List");
    auto nested=createFolder(branch,L"Archived");
    auto branchRow=folderRow(branch);
    auto nestedRow=folderRow(nested);
    check(!probe.resets && probe.inserts==3 && !probe.deletes && branchRow && nestedRow && TreeView_GetFirstVisible(gTree)==top &&
          treeItemIsRevealed(findTreeRequest(request)) &&
          TreeView_GetChild(gTree,folderRow(root))==branchRow && TreeView_GetNextSibling(gTree,branchRow)==sourceRow &&
          TreeView_GetChild(gTree,branchRow)==nestedRow && TreeView_GetNextSibling(gTree,nestedRow)==findTreeRequest(request),
          "new subfolders precede existing requests without replacing sibling rows");
    duplicateRequest(source);
    auto copy=selectedTab()->request;
    check(!probe.resets && copy!=source && copy->cases.size()==1 &&
          TreeView_GetNextSibling(gTree,sourceRow)==findTreeRequest(copy) && TreeView_GetChild(gTree,findTreeRequest(copy)),
          "duplicating a request inserts its cases next to the source");
    moveRequestDirect(copy,nested);
    auto copyRow=findTreeRequest(copy);
    auto caseRow=findTreeValue(NodeRef::Kind::Case,copy->cases.front().get());
    check(!probe.resets && copyRow && caseRow && TreeView_GetParent(gTree,copyRow)==nestedRow &&
          TreeView_GetParent(gTree,caseRow)==copyRow && findTreeRequest(source)==sourceRow,
          "moving a copied request reparents its cases and keeps unrelated rows");
    openRequest(request);
    TreeView_SelectSetFirstVisible(gTree,top);
    probe={};
    deleteConfirmedRequest(request);
    check(!probe.resets && !probe.inserts && probe.deletes==1 && branch->requests.empty() &&
          TreeView_GetFirstVisible(gTree)==top && findTreeRequest(copy)==copyRow && gTabs.size()==2,
          "deleting an open request removes its row and tab without scrolling to another tab");
    TreeView_Expand(gTree,branchRow,TVE_EXPAND);
    TreeView_Expand(gTree,nestedRow,TVE_EXPAND);
    TreeView_Expand(gTree,copyRow,TVE_EXPAND);
    openRequest(copy,copy->cases.front().get());
    TreeView_SelectSetFirstVisible(gTree,top);
    gDragRequest=source;gDragTarget=nested;gDragHover=nestedRow;
    deleteConfirmedFolder(branch);
    check(!probe.resets && !probe.inserts && TreeView_GetCount(gTree)==originalCount && findTreeRequest(source)==sourceRow &&
          TreeView_GetFirstVisible(gTree)==top && gTabs.size()==1 && selectedTab()==originalTab &&
          !gDragRequest && !gDragTarget && !gDragHover,
          "deleting a nested branch closes its request and case tabs and preserves the visible page");

    setText(gSearch,L"catalog-match");refreshSidebar();
    probe={};
    auto extra=createFolder(nullptr,L"Other");
    auto hidden=createRequest(extra,L"Hidden");
    check(!probe.resets && !probe.inserts && !TreeView_GetRoot(gTree) && textOf(gSearch)==L"catalog-match",
          "creating a nonmatching folder and request keeps the active empty filter");
    auto hit=createRequest(extra,L"catalog-match");
    check(!probe.resets && folderRow(extra) && findTreeRequest(hit) && !findTreeRequest(hidden) &&
          TreeView_GetChild(gTree,folderRow(extra))==findTreeRequest(hit),
          "creating a matching request inserts its hidden parent and only the matching row");
    auto hitRow=findTreeRequest(hit);
    auto filteredOut=createRequest(extra,L"Outside current search");
    check(!gTreeSelection && !TreeView_GetSelection(gTree) && selectedTab()->request==filteredOut &&
          findTreeRequest(hit)==hitRow && !findTreeRequest(filteredOut),
          "opening a filtered-out request clears the previous tree command target without replacing the hit");
    deleteConfirmedRequest(filteredOut);
    deleteConfirmedRequest(hit);
    check(!probe.resets && !TreeView_GetRoot(gTree) && textOf(gSearch)==L"catalog-match",
          "removing the last matching request hides its ancestor without clearing the filter");
    setText(gSearch,L"");refreshSidebar();
    check(TreeView_GetNextSibling(gTree,folderRow(root))==folderRow(extra) && findTreeRequest(hidden) &&
          TreeView_GetChild(gTree,folderRow(extra))==findTreeRequest(hidden),
          "clearing the filter shows the surviving new folder and request in order");
    auto existing=createFolder(extra,L"Existing");
    auto existingRow=folderRow(existing);
    auto hiddenRow=findTreeRequest(hidden);
    OpenApiImportPlan plan;
    plan.groups={{"Existing",{0}},{"New",{0}},{"",{1}}};
    plan.requests.resize(2);
    plan.requests[0].name="Tagged";plan.requests[0].method="GET";plan.requests[0].url="/tagged";
    plan.requests[1].name="Direct";plan.requests[1].method="GET";plan.requests[1].url="/direct";
    auto import=[&](){
        SaveSelection changed;
        applyOpenApiImport(*extra,plan,true,&changed.requests);
        gSidebar.mergeImport(*extra,changed.requests);
        return saveSelection(std::move(changed),false);
    };
    probe={};
    check(import() && !probe.resets && probe.inserts==4 && !probe.deletes &&
          folderRow(existing)==existingRow && TreeView_GetNextSibling(gTree,existingRow)==folderRow(extra->children.back().get()) &&
          TreeView_GetNextSibling(gTree,folderRow(extra->children.back().get()))==hiddenRow &&
          TreeView_GetNextSibling(gTree,hiddenRow)==findTreeRequest(extra->requests.back().get()),
          "import appends tagged and direct requests while preserving existing folders and sibling order");
    auto direct=findTreeRequest(extra->requests.back().get());
    plan.requests[1].name="Updated";
    probe={};
    check(import() && !probe.resets && !probe.inserts && !probe.deletes && extra->requests.back()->name=="Updated" &&
          findTreeRequest(extra->requests.back().get())==direct,"overwriting an imported request reuses its row");
    deleteConfirmedFolder(extra);
    RemoveWindowSubclass(gTree,observeTreeRedraw,72);
}
static void runCatalogTreeTests() {
    const auto original=gSavedContent;
    const auto previousSave=gServices.saveChanges;
    gServices.saveChanges=[](const AppData&,const SaveDelta&){return WorkspaceSave::Saved;};
    auto& requests=gData.folders.front()->requests;
    const size_t count=requests.size();
    // Leave a full page of siblings below the selected request so the tree can scroll.
    const UINT rows=TreeView_GetVisibleCount(gTree)+4;
    for(UINT i=0;i<rows;++i){
        auto row=std::make_unique<ApiRequest>();
        row->name=row->id="scroll-"+std::to_string(i);
        requests.push_back(std::move(row));
    }
    auto target=requests[count+1].get();
    rebuildTree();
    auto next=findTreeRequest(requests[count+2].get());
    TreeRedrawProbe probe;SetWindowSubclass(gTree,observeTreeRedraw,72,(DWORD_PTR)&probe);
    {
        const auto active=selectedTab();
        auto folder=TreeView_GetRoot(gTree);
        auto other=requests[1].get();
        for(bool closeOthers:{false,true}){
            openRequest(other);
            int background=gSelectedTab;
            openRequest(active->request);
            TreeView_SelectItem(gTree,folder);
            TreeView_SelectSetFirstVisible(gTree,next);
            if(closeOthers)closeTabRange(gSelectedTab,IDM_TAB_CLOSE_OTHERS);
            else closeTab(background);
            check(!probe.resets && gTabs.size()==1 && selectedTab()==active &&
                  TreeView_GetSelection(gTree)==folder && TreeView_GetFirstVisible(gTree)==next,
                  closeOthers?"closing other tabs preserves the selected folder and scroll position":
                              "closing a background tab preserves the selected folder and scroll position");
        }
        openRequest(other);
        TreeView_SelectSetFirstVisible(gTree,next);
        closeTab(gSelectedTab);
        check(!probe.resets && selectedTab()==active && TreeView_GetSelection(gTree)==findTreeRequest(active->request) &&
              TreeView_GetFirstVisible(gTree)==next,
              "closing the active tab selects the surviving request without scrolling back to it");
    }
    openRequest(target);
    {
        const auto retained=findTreeRequest(target);
        const auto originalCount=TreeView_GetCount(gTree);
        TreeView_SelectSetFirstVisible(gTree,next);
        setText(gSearch,L"scroll-1");refreshSidebar();
        setText(gSearch,L"scroll-");refreshSidebar();
        check(!probe.resets && findTreeRequest(target)==retained &&
              TreeView_GetNextSibling(gTree,retained)==findTreeRequest(requests[count+2].get()),
              "broadening a search inserts siblings around existing results in catalog order");
        setText(gSearch,L"no such row");refreshSidebar();
        SendMessageW(gClearSearch,BM_CLICK,0,0);
        next=findTreeRequest(requests[count+2].get());
        check(!probe.resets && TreeView_GetCount(gTree)==originalCount && TreeView_GetFirstVisible(gTree)==next &&
              gTreeSelection && gTreeSelection->value==target && TreeView_GetSelection(gTree)==findTreeRequest(target),
              "clearing an empty filter restores the pre-search viewport and selection");
    }
    const auto tab=selectedTab();
    auto append=[&](const wchar_t* name){
        auto draft=captureCaseDraft(*tab,false);
        auto item=draft.get();
        saveCaseDraft(tab,name,std::move(draft));
        return item;
    };
    auto row=[](ApiRequestCase* item){return findTreeValue(NodeRef::Kind::Case,item);};
    auto top=findTreeRequest(requests[count].get());
    auto parent=findTreeRequest(target);
    TreeView_SelectSetFirstVisible(gTree,top);
    probe={};
    auto first=append(L"receipt one");
    check(!probe.resets && probe.inserts==1 && findTreeRequest(target)==parent && findTreeRequest(requests[count+2].get())==next &&
          TreeView_GetFirstVisible(gTree)==top && TreeView_GetSelection(gTree)==parent &&
          row(first) && TreeView_GetChild(gTree,parent)==row(first) && !treeItemIsRevealed(row(first)),
          "the first Save Case inserts one child without scrolling, expanding or replacing sidebar rows");
    TreeView_Expand(gTree,parent,TVE_EXPAND);
    TreeView_SelectSetFirstVisible(gTree,next);
    auto firstRow=row(first);
    auto second=append(L"receipt two");
    check(!probe.resets && probe.inserts==2 && TreeView_GetFirstVisible(gTree)==next && TreeView_GetSelection(gTree)==parent &&
          firstRow && row(first)==firstRow && row(second) && TreeView_GetNextSibling(gTree,firstRow)==row(second) &&
          treeItemIsRevealed(row(second)),
          "appending to an expanded request above the viewport keeps the same first visible sibling");
    {
        const auto save=gServices.saveChanges;
        const auto previousChoice=closeChoice;
        const auto previousPrompts=closePrompts;
        const auto previousFailure=gSaveFailed;
        const auto previousLabel=textOf(gSave);
        gServices.saveChanges=[](const AppData&,const SaveDelta&){return WorkspaceSave::Failed;};
        probe={};
        auto draft=append(L"failed receipt");
        gServices.saveChanges=save;
        check(!probe.resets && probe.inserts==1 && selectedTab()->requestCase==draft && tabDirty(*selectedTab()) &&
              row(draft) && treeItemIsRevealed(row(draft)) && TreeView_GetFirstVisible(gTree)==next,
              "a failed Save Case opens the editable draft without scrolling back to the expanded request");
        closeChoice=IDNO;
        closeTab(gSelectedTab);
        closeChoice=previousChoice;
        closePrompts=previousPrompts;
        gSaveFailed=previousFailure;
        KillTimer(gWindow,SAVE_FEEDBACK_TIMER);
        setText(gSave,previousLabel);
        updateDirtyStatus();
        check(!probe.resets && probe.deletes==1 && selectedTab()==tab && target->cases.size()==2 &&
              row(first)==firstRow && TreeView_GetFirstVisible(gTree)==next,
              "discarding the failed draft leaves the original cases and visible page in place");
    }
    TreeView_Expand(gTree,parent,TVE_COLLAPSE);

    setText(gSearch,L"receipt");refreshSidebar();
    parent=findTreeRequest(target);
    auto lastHit=row(second);
    TreeView_Expand(gTree,parent,TVE_COLLAPSE);
    probe={};
    auto third=append(L"receipt three");
    check(!probe.resets && probe.inserts==1 && findTreeRequest(target)==parent && lastHit && row(second)==lastHit &&
          row(third) && TreeView_GetNextSibling(gTree,lastHit)==row(third) && !treeItemIsRevealed(row(third)),
          "a matching case appends to an existing search result without undoing its manual collapse");

    setText(gSearch,L"new result");refreshSidebar();
    probe={};
    auto hidden=append(L"unrelated");
    check(!probe.resets && !probe.inserts && !row(hidden) && !TreeView_GetRoot(gTree),
          "a saved case outside the active filter leaves an empty search unchanged");
    auto match=append(L"new result");
    check(!probe.resets && row(match) && treeItemIsRevealed(row(match)) && !row(first) && !row(second) && !row(third) &&
          !(GetWindowLongPtrW(gSearchEmpty,GWL_STYLE)&WS_VISIBLE),
          "a new case can turn an empty search into a visible result with only matching children");
    setText(gSearch,L"");refreshSidebar();
    parent=findTreeRequest(target);
    check(parent && TreeView_GetNextSibling(gTree,parent)==findTreeRequest(requests[count+2].get()) &&
          TreeView_GetChild(gTree,parent)==row(first) && TreeView_GetNextSibling(gTree,row(first))==row(second) &&
          TreeView_GetNextSibling(gTree,row(second))==row(third) && TreeView_GetNextSibling(gTree,row(third))==row(hidden) &&
          TreeView_GetNextSibling(gTree,row(hidden))==row(match),
          "clearing the filter preserves request order and the insertion order of saved cases");

    TreeView_Expand(gTree,parent,TVE_EXPAND);
    openRequest(target,second);
    next=findTreeRequest(requests[count+2].get());
    TreeView_SelectSetFirstVisible(gTree,next);
    firstRow=row(first);
    auto thirdRow=row(third);
    probe={};
    deleteConfirmedCase(target,second);
    check(!probe.resets && !probe.inserts && probe.deletes==1 && selectedTab()==tab &&
          TreeView_GetFirstVisible(gTree)==next && findTreeRequest(target)==parent &&
          row(first)==firstRow && row(third)==thirdRow && TreeView_GetNextSibling(gTree,firstRow)==thirdRow &&
          treeItemIsRevealed(thirdRow),
          "deleting the active case closes its tab without scrolling to the offscreen request or replacing sibling rows");

    auto topCase=append(L"top row");
    openRequest(requests.back().get());
    openRequest(target,topCase);
    TreeView_SelectSetFirstVisible(gTree,row(topCase));
    probe={};
    deleteConfirmedCase(target,topCase);
    check(!probe.resets && !probe.inserts && probe.deletes==1 && TreeView_GetFirstVisible(gTree)==next &&
          TreeView_GetSelection(gTree)==findTreeRequest(requests.back().get()),
          "deleting the top row keeps its successor in place even when the next active tab is offscreen");
    closeTab(gSelectedTab,false);

    setText(gSearch,L"receipt");refreshSidebar();
    parent=findTreeRequest(target);
    thirdRow=row(third);
    selectTreeRequest(target);TreeView_Expand(gTree,parent,TVE_COLLAPSE);
    probe={};
    deleteConfirmedCase(target,first);
    check(!probe.resets && !probe.inserts && TreeView_GetSelection(gTree)==parent &&
          row(third)==thirdRow && TreeView_GetChild(gTree,parent)==thirdRow && !treeItemIsRevealed(thirdRow),
          "removing a search hit keeps the remaining result under its selected, collapsed parent");
    deleteConfirmedCase(target,third);
    check(!probe.resets && !TreeView_GetRoot(gTree) && (GetWindowLongPtrW(gSearchEmpty,GWL_STYLE)&WS_VISIBLE),
          "deleting the last hit hides its ancestors and shows the empty search state");
    setText(gSearch,L"");refreshSidebar();
    parent=findTreeRequest(target);
    check(parent && row(hidden) && row(match) && TreeView_GetChild(gTree,parent)==row(hidden) &&
          TreeView_GetNextSibling(gTree,row(hidden))==row(match) && target->cases.size()==2,
          "clearing the filter restores only the cases that survived deletion");
    selectTreeRequest(target);
    probe={};
    deleteConfirmedCase(target,hidden);
    deleteConfirmedCase(target,match);
    check(!probe.resets && !probe.inserts && probe.deletes==2 && target->cases.empty() &&
          findTreeRequest(target)==parent && TreeView_GetSelection(gTree)==parent && !TreeView_GetChild(gTree,parent),
          "deleting the final case leaves its selected request intact without children");
    RemoveWindowSubclass(gTree,observeTreeRedraw,72);
    closeTab(gSelectedTab,false);
    runRenameTreeTests(requests[count+2].get());
    runFolderTreeTests(requests[count+2].get());
    const auto beforeDelete=TreeView_GetCount(gTree);
    auto successor=requests[count+2].get();
    TreeView_SelectSetFirstVisible(gTree,findTreeRequest(target));
    setText(gSearch,L"scroll-1");refreshSidebar();
    selectTreeRequest(target);
    probe={};SetWindowSubclass(gTree,observeTreeRedraw,72,(DWORD_PTR)&probe);
    // An edit can flush a pending search before the debounce timer fires.
    setText(gSearch,L"no remaining hit");
    deleteConfirmedRequest(target);
    check(!probe.resets && !TreeView_GetRoot(gTree) && !gTreeSelection,
          "a pending filter and a deletion remove the old items in one update");
    setText(gSearch,L"");refreshSidebar();
    check(!probe.resets && TreeView_GetFirstVisible(gTree)==findTreeRequest(successor) &&
          TreeView_GetCount(gTree)+1==beforeDelete,
          "clearing search resumes at the successor when the original top row was deleted");
    RemoveWindowSubclass(gTree,observeTreeRedraw,72);
    requests.resize(count);
    gSavedContent=original;
    gServices.saveChanges=previousSave;
    rebuildTree();updateDirtyStatus();
}
static void selectEditorPage(int page) {
    TabCtrl_SetCurSel(gEditorTabs, page);
    NMHDR change{gEditorTabs, IDC_EDITOR_TABS, TCN_SELCHANGE};
    SendMessageW(gWindow, WM_NOTIFY, IDC_EDITOR_TABS, (LPARAM)&change);
}

static void selectBodyType(int index) {
    SendMessageW(gBodyType, CB_SETCURSEL, index, 0);
    SendMessageW(gWindow, WM_COMMAND, MAKEWPARAM(IDC_BODY_TYPE, CBN_SELCHANGE), (LPARAM)gBodyType);
}

static void runTabBodyRetentionTests(ApiRequest* request, ApiRequest* second) {
    openRequest(request, request->cases.front().get());
    openRequest(second);
    const auto active = selectedTab();
    selectEditorPage(2);
    const auto original = textOf(gBody);
    SendMessageW(gBody, EM_SETSEL, 6, 10);
    SendMessageW(gBody, EM_REPLACESEL, TRUE, (LPARAM)L"false");
    SendMessageW(gBody, EM_SETSEL, 2, 4);
    const auto edited = textOf(gBody);
    int writes = 0;
    SetWindowSubclass(gBody, observeEditorWrites, 72, (DWORD_PTR)&writes);
    auto retained = [&] {
        CHARRANGE selection{};
        SendMessageW(gBody, EM_EXGETSEL, 0, (LPARAM)&selection);
        return selectedTab() == active && gDisplayedTab.lock() == active && !writes &&
               selection.cpMin == 2 && selection.cpMax == 4 && SendMessageW(gBody, EM_CANUNDO, 0, 0) &&
               textOf(gBody) == edited && second->body == toUtf8(edited);
    };
    selectEditorPage(1);
    selectEditorPage(0);
    selectEditorPage(2);
    check(retained(), "Headers and Params preserve this tab's loaded body, selection and undo history");
    closeTab(0);
    check(gTabs.size() == 2 && gSelectedTab == 1 && retained(),
          "closing an earlier tab preserves the selected body's text, selection and undo history without reloading");
    closeTabRange(gSelectedTab, IDM_TAB_CLOSE_OTHERS);
    check(gTabs.size() == 1 && gSelectedTab == 0 && retained(),
          "closing other tabs keeps the active body editor intact");
    openRequest(second);
    switchRequestTab(false);
    check(retained(), "reselecting the active request leaves the body editor intact");
    RemoveWindowSubclass(gBody, observeEditorWrites, 72);
    SendMessageW(gBody, EM_UNDO, 0, 0);
    saveEditor();
    check(textOf(gBody) == original && !tabDirty(*active), "undo after closing other tabs restores the saved body");
    closeTab(gSelectedTab);
    openRequest(request);
}
static void runTreeDiscardRedrawTests(ApiRequest* request) {
    const int previousChoice=closeChoice;closeChoice=IDNO;
    const auto saved=RequestContent::from(*request);
    setText(gUrl,L"http://127.0.0.1/discard-tree-filter");saveEditor();
    setText(gSearch,L"discard-tree-filter");refreshSidebar();
    check(findTreeRequest(request)!=nullptr,"edited request URL appears in sidebar search before discard");
    TreeRedrawProbe probe;SetWindowSubclass(gTree,observeTreeRedraw,72,(DWORD_PTR)&probe);
    closeTab(gSelectedTab);
    check(gTabs.empty()&&RequestContent::from(*request)==saved&&!findTreeRequest(request),
          "discarding request changes updates sidebar search membership");
    check(!probe.resets&&!probe.inserts&&probe.deletes&&probe.redrawEnabled,
          "discard removes the obsolete search result without rebuilding the sidebar");

    setText(gSearch,L"");refreshSidebar();openRequest(request);
    auto originalRow=findTreeRequest(request);
    probe={};
    createRequest(gData.folders.front().get(),L"Discard tree fixture");
    closeTab(gSelectedTab);
    check(gTabs.size()==1&&selectedTab()->request==request&&gData.folders[0]->requests.size()==2&&
          TreeView_GetCount(gTree)==4&&findTreeRequest(request)==originalRow&&!probe.resets&&
          probe.inserts==1&&probe.deletes==1&&probe.redrawEnabled,
          "creating and discarding a new request inserts and removes only its own tree row");
    RemoveWindowSubclass(gTree,observeTreeRedraw,72);closeChoice=previousChoice;
}
static void checkFlatEditorBorder(HWND editor) {
    RECT bounds{},client{};GetWindowRect(editor,&bounds);GetClientRect(editor,&client);
    POINT origin{};ClientToScreen(editor,&origin);
    const int width=bounds.right-bounds.left,height=bounds.bottom-bounds.top;
    HDC screen=GetDC(editor),buffer=CreateCompatibleDC(screen);
    HBITMAP bitmap=CreateCompatibleBitmap(screen,width,height);auto previous=SelectObject(buffer,bitmap);
    PatBlt(buffer,0,0,width,height,BLACKNESS);
    SendMessageW(editor,WM_PRINT,(WPARAM)buffer,PRF_CLIENT|PRF_NONCLIENT|PRF_ERASEBKGND);
    const COLORREF border=GetFocus()==editor?COLOR_ACCENT:COLOR_BORDER;
    bool even=true;
    for(int x=0;x<width;++x)even=even&&GetPixel(buffer,x,0)==border&&GetPixel(buffer,x,height-1)==border;
    for(int y=0;y<height;++y)even=even&&GetPixel(buffer,0,y)==border&&GetPixel(buffer,width-1,y)==border;
    check(even,"code editor paints all four border edges with one uniform color");
    check(!(GetWindowLongPtrW(editor,GWL_STYLE)&WS_BORDER)&&
          !(GetWindowLongPtrW(editor,GWL_EXSTYLE)&(WS_EX_CLIENTEDGE|WS_EX_STATICEDGE))&&
          origin.x-bounds.left==1&&origin.y-bounds.top==1,
          "code editor reserves a single pixel for its custom border without a native inset edge");
    SelectObject(buffer,previous);DeleteObject(bitmap);DeleteDC(buffer);ReleaseDC(editor,screen);
}
static LRESULT CALLBACK countBodyReads(HWND h, UINT message, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data) {
    if (message == WM_GETTEXT || message == EM_GETTEXTEX) ++*reinterpret_cast<int*>(data);
    return DefSubclassProc(h, message, w, l);
}

static void testDeferredBody(ApiRequest* second) {
    const auto original = gSavedContent.requests.at(second->id);
    const auto previousSave = gServices.saveChanges;
    const int previousChoice = closeChoice;
    closeChoice = IDNO;
    const string large(2 * 1024 * 1024, 'x');
    second->bodyType = "Raw";
    second->body = large;
    int reads = 0, writes = 0;
    SetWindowSubclass(gBody, countBodyReads, 91, (DWORD_PTR)&reads);
    SetWindowSubclass(gBody, observeEditorWrites, 72, (DWORD_PTR)&writes);
    const auto start = std::chrono::steady_clock::now();
    openRequest(second);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    std::cout << "2 MiB request switch to Params (us): "
              << std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count() << '\n';
    selectEditorPage(1);
    // A late notification or the fallback EDIT's forced read must not bind
    // the previous document to a tab that has never displayed its body.
    SendMessageW(gWindow, WM_COMMAND, MAKEWPARAM(IDC_BODY, EN_CHANGE), (LPARAM)gBody);
    SendMessageW(gWindow, WM_TIMER, DIRTY_TIMER, 0);
    SendMessageW(gWindow, WM_TIMER, BODY_STYLE_TIMER, 0);
    syncBodyDraft(*selectedTab(), true);
    const auto sent=snapshotCurrent();
    check(!selectedTab()->bodyPending && sent.body == large && sent.body.sameSnapshot(second->body) && !reads && !writes,
          "Params, Headers and send snapshots leave a hidden 2 MiB body untouched");
    auto completion=new HttpCompletion();
    completion->tab=selectedTab();
    completion->request=sent;
    completion->result.transportSuccess=true;
    completion->result.statusCode=200;
    SendMessageW(gWindow,WM_HTTP_DONE,(WPARAM)completion,0);
    check(selectedTab()->responseRequest && selectedTab()->responseRequest->body.sameSnapshot(sent.body) &&
          matchesResponse(*selectedTab(),snapshotCurrent()),
          "Save Case retains the sent request without allocating a second large body");
    duplicateSelectedTab();
    check(selectedTab()->request != second && selectedTab()->request->body.sameSnapshot(sent.body) && !reads && !writes,
          "duplicating an unopened body copies the model without accessing the editor");
    closeTab(gSelectedTab);
    bool submitted = false;
    gServices.saveChanges = [&](const AppData&, const SaveDelta& delta) {
        submitted = delta.requests.size() == 1 && delta.requests.front()->body.sameSnapshot(sent.body);
        return WorkspaceSave::Saved;
    };
    check(saveNow(false,true) && finishSave() && submitted && !reads && !writes &&
          !tabDirty(*selectedTab()) && gSavedContent.requests.at(second->id).body.sameSnapshot(sent.body),
          "the HTTP snapshot, background save and committed baseline share the same 2 MiB body");
    gServices.saveChanges = previousSave;

    selectEditorPage(2);
    check(writes == 1 && textOf(gBody) == toWide(large) && !tabDirty(*selectedTab()) &&
          !SendMessageW(gBody, EM_CANUNDO, 0, 0), "first visit loads the complete body once without creating an edit");
    RemoveWindowSubclass(gBody, countBodyReads, 91);
    selectEditorPage(0);
    // A same-tab reload, such as an import overwrite, invalidates even an
    // editor which has already been displayed and then hidden.
    second->bodyType = "None";
    second->body = R"({"value":?})";
    check(sent.body==large && sent.body.sameSnapshot(gSavedContent.requests.at(second->id).body),
          "replacing the body leaves the in-flight request and saved version intact");
    loadEditor();
    selectEditorPage(2);
    selectBodyType(2);
    selectBodyType(3);
    check(writes == 1 && snapshotCurrent().body == second->body,
          "None and both form modes preserve hidden text without loading it");
    selectBodyType(1);
    check(writes == 2 && textOf(gBody) == LR"({"value":?})" && !selectedTab()->bodyPending,
          "switching to JSON loads the replacement body instead of the previous document");
    selectEditorPage(0);
    loadEditor();
    sendCurrent();
    wchar_t error[16]{};
    SendMessageW(gBody, EM_GETSELTEXT, 0, (LPARAM)error);
    check(!selectedTab()->sending && gEditorPage == 2 && writes == 3 && wstring(error) == L"?",
          "send validation opens a deferred JSON body before selecting the offending character");
    RemoveWindowSubclass(gBody, observeEditorWrites, 72);
    gSavedContent.requests.at(second->id) = original;
    closeTab(gSelectedTab);
    closeChoice = previousChoice;
    check(original.matches(*second) && !workspaceDirty(), "discard restores the original request after lazy editing");
}

static void testImportedRawBody(ApiRequest* request) {
    OpenApiImportPlan plan;
    wstring error;
    const auto document=R"({"openapi":"3.0.3","paths":{
        "/raw":{"post":{"requestBody":{"content":{"text/plain":{"example":"A\u0000B"}}}}}
    }})";
    if(!prepareOpenApiImport(document,plan,error,"https://example.test/api.json") || plan.requests.size()!=1){
        check(false,"import a raw example with an embedded NUL");
        return;
    }
    const auto previousChoice=closeChoice;
    closeChoice=IDNO;
    plan.requests.front().apply(*request);
    openRequest(request);
    const string original("A\0B",3);
    check(request->bodyType=="Raw" && snapshotCurrent().body==original,
          "an unopened imported Raw body retains the original bytes");
    selectEditorPage(2);
    check(textOf(gBody)==L"A\u2400B" && snapshotCurrent().body==original,
          "a request NUL is visible without truncating the editable text");
    SendMessageW(gBody,EM_SETSEL,0,0);
    SendMessageW(gBody,EM_REPLACESEL,TRUE,(LPARAM)L"X");
    check(snapshotCurrent().body=="X"+original && captureCaseDraft(*selectedTab(),false)->body=="X"+original,
          "a prefix edit preserves the NUL and suffix in send and case snapshots");
    SendMessageW(gBody,EM_SETSEL,2,3);
    SendMessageW(gBody,EM_REPLACESEL,TRUE,(LPARAM)L"");
    check(snapshotCurrent().body=="XAB","deleting the NUL symbol removes just the corresponding byte");
    SendMessageW(gBody,EM_UNDO,0,0);
    check(snapshotCurrent().body=="X"+original,"undo restores a deleted NUL as the original byte");

    // A literal control picture is distinct from the byte it represents.
    const string literal=toUtf8(L"\u2400\u241B中文");
    const auto mixed=string("\0\0",2)+literal+string(1,'\0');
    request->body=mixed;
    loadEditor();
    syncBodyDraft(*selectedTab(),true);
    check(request->body==mixed,"adjacent and trailing NULs round-trip alongside literal control pictures");
    request->body=literal;
    loadEditor();
    syncBodyDraft(*selectedTab(),true);
    check(request->body==literal && textOf(gBody)==toWide(literal),
          "reloading ordinary text turns off NUL handling and preserves literal symbols");
    closeTab(gSelectedTab);
    closeChoice=previousChoice;
    check(!workspaceDirty(),"discard restores the Raw body fixture");
}

static LRESULT CALLBACK countBodyStreams(HWND h, UINT message, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data) {
    if (message == EM_STREAMIN) ++*reinterpret_cast<int*>(data);
    return DefSubclassProc(h, message, w, l);
}

static void testRequestSpinner() {
    const UINT originalDpi=gDpi;
    HDC screen=GetDC(gWindow),dc=CreateCompatibleDC(screen);
    HBITMAP bitmap=CreateCompatibleBitmap(screen,48,48);
    auto old=SelectObject(dc,bitmap);
    RECT area{0,0,48,48};
    const auto start=std::chrono::steady_clock::now();
    for(UINT dpi:{96u,120u,144u,168u,192u}){
        gDpi=dpi;
        bool visible=true;
        for(COLORREF face:{COLOR_TAB_ACTIVE,COLOR_WHITE}){
            auto expected=[&](size_t age){return age<std::size(SPINNER_TRAIL)?SPINNER_TRAIL[age]:face;};
            for(int frame=0;frame<=8;++frame){
                ui::drawing::solidRect(dc,area,face);
                drawRequestSpinner(dc,24,24,start,start+std::chrono::milliseconds(100*frame));
                // Track the head, each fading dot and the gap as they pass the top and left.
                visible &= GetPixel(dc,24,24-px(5))==expected(frame%8);
                visible &= GetPixel(dc,24-px(5),24)==expected((frame+2)%8);
            }
        }
        if(!visible)std::cout<<"Missing spinner pixels at "<<dpi<<" DPI\n";
        check(visible,"request spinner shows the rotating head, four trailing dots and gap on tabs and summaries");
    }
    gDpi=originalDpi;
    SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);ReleaseDC(gWindow,screen);
}

static void testEditorJson() {
    const string source=R"({"x":[1.230e+4,{},[]],"x":{"a":"\u540C\/b"}})";
    string expanded, compact;
    check(formatJsonForEditor(source,false,expanded).empty() && expanded.find("\r\n")!=string::npos &&
          formatJsonForEditor(expanded,true,compact).empty() &&
          compact==R"({"x":[1.230e+4,{},[]],"x":{"a":"同/b"}})",
          "editor JSON preserves duplicate keys, numeric spelling and nested containers");
    check(!isValidJson(R"([1,])") && !isValidJson(R"({"a":{},"b":[1,2})") &&
          !isValidJson(R"({"a":[1],})") && !isValidJson(R"([true] false)") &&
          !isValidJson(R"([{"a":false} null])") && !isValidJson(R"({"a" 1})"),
          "syntax-only JSON validation rejects trailing commas, wrong delimiters and missing separators");
    const string deep=string(4096,'[')+"1"+string(4096,']');
    check(isValidJson(deep) && !formatJsonForEditor(deep,false,expanded).empty() && expanded.empty() &&
          formatJsonForEditor(deep,true,compact).empty() && compact==deep,
          "deep JSON validates without recursion and oversized indentation never yields partial text");
    check(!validateJsonBody(string(JsonExpandedByteLimit+1,' '),JsonCheck::Compress).empty(),
          "compressing editor text has a bounded input size");
}

static void runBodyEditorTests(ApiRequest* request,ApiRequest* second) {
    testEditorJson();
    const auto original=RequestContent::from(*second);const UINT originalDpi=gDpi;
    RECT originalWindow{};GetWindowRect(gWindow,&originalWindow);
    openRequest(second);
    second->body="{\r\n  \"message\": \"中文\",\r\n  \"count\": 12,\r\n  \"ok\": true,\r\n  \"empty\": null\r\n}";
    loadEditor();selectEditorPage(2);
    const auto initialText=textOf(gBody);const auto initialContent=RequestContent::from(*second);
    wchar_t bodyClass[64]{},responseClass[64]{};GetClassNameW(gBody,bodyClass,64);GetClassNameW(gResponseBody,responseClass,64);
    check(gRichEditModule&&wstring(bodyClass)==responseClass,"request and response bodies use the same native code editor");
    check(uniformLineSpacing(gBody,6),"request JSON keeps Chinese and ASCII lines equally spaced");
    auto formatAt=[&](const wstring& needle){
        const auto text=codeEditorText(gBody);const auto start=text.find(needle);
        SendMessageW(gBody,EM_SETSEL,start,start+needle.size());CHARFORMAT2W format{};format.cbSize=sizeof(format);
        SendMessageW(gBody,EM_GETCHARFORMAT,SCF_SELECTION,(LPARAM)&format);return format;
    };
    auto key=formatAt(L"message"),value=formatAt(L"中文"),number=formatAt(L"12"),boolean=formatAt(L"true");
    check(key.crTextColor==RGB(29,78,160)&&(key.dwEffects&CFE_BOLD)&&value.crTextColor==RGB(21,128,61)&&
          !(value.dwEffects&CFE_BOLD)&&number.crTextColor==RGB(180,83,9)&&boolean.crTextColor==RGB(126,34,206),
          "request JSON keys, strings, numbers, and literals match the response palette");
    SendMessageW(gBody,EM_SETSEL,3,11);CHARRANGE before{},after{};POINT scrollBefore{},scrollAfter{};
    SendMessageW(gBody,EM_EXGETSEL,0,(LPARAM)&before);SendMessageW(gBody,EM_GETSCROLLPOS,0,(LPARAM)&scrollBefore);
    SendMessageW(gBody,EM_SETMODIFY,FALSE,0);updateBodyAppearance();
    SendMessageW(gBody,EM_EXGETSEL,0,(LPARAM)&after);SendMessageW(gBody,EM_GETSCROLLPOS,0,(LPARAM)&scrollAfter);
    check(before.cpMin==after.cpMin&&before.cpMax==after.cpMax&&scrollBefore.x==scrollAfter.x&&scrollBefore.y==scrollAfter.y&&
          !SendMessageW(gBody,EM_GETMODIFY,0,0)&&!SendMessageW(gBody,EM_CANUNDO,0,0)&&textOf(gBody)==initialText&&
          RequestContent::from(*second)==initialContent,"syntax styling preserves selection, scroll, text, dirty state, and empty undo history");

    SendMessageW(gBody,EM_SETSEL,(WPARAM)-1,-1);SendMessageW(gBody,EM_REPLACESEL,TRUE,(LPARAM)L" ");
    const auto edited=textOf(gBody);SendMessageW(gWindow,WM_TIMER,BODY_STYLE_TIMER,0);
    SendMessageW(gBody,EM_UNDO,0,0);updateBodyAppearance();
    check(textOf(gBody)==initialText&&SendMessageW(gBody,EM_CANREDO,0,0),"JSON highlighting leaves the text edit undoable and preserves redo");
    SendMessageW(gBody,EM_REDO,0,0);updateBodyAppearance();
    check(textOf(gBody)==edited&&second->body==toUtf8(edited),"redo restores body text and the request model after highlighting");

    setText(gBody,L"{\"kk\":1,\"message\":\"中文\"}");const auto compact=textOf(gBody);
    formatCurrentJson(false);check(textOf(gBody).find(L'\n')!=wstring::npos,"request JSON still formats as editable multiline text");
    SendMessageW(gBody,EM_UNDO,0,0);updateBodyAppearance();
    check(textOf(gBody)==compact,"formatting JSON is one undoable text edit");
    setText(gBody,L"{\r\n  \"a\": 1,\r\n  \"b\": 2,\r\n  \"c\": 3\r\n}");updateBodyAppearance();
    const auto digit=codeEditorText(gBody).find(L"2");
    SendMessageW(gBody,EM_SETSEL,digit,digit+1);SendMessageW(gBody,EM_REPLACESEL,TRUE,(LPARAM)L"true");
    int lineWrites=0;
    SetWindowSubclass(gBody,countStyleWrites,93,(DWORD_PTR)&lineWrites);
    updateBodyAppearance();
    RemoveWindowSubclass(gBody,countStyleWrites,93);
    check(lineWrites==3 && formatAt(L"true").crTextColor==RGB(126,34,206) &&
          formatAt(L"3").crTextColor==RGB(180,83,9),"editing one JSON line only repaints its key and value");
    wstring denseBody=L"[";
    for(int i=0;i<5000;++i)denseBody+=L"{\"key\":true},\r\n";
    denseBody+=L"null]";
    const auto start=GetTickCount64();
    setText(gBody,denseBody);updateBodyAppearance();
    int styles=0;
    SetWindowSubclass(gBody,countStyleWrites,93,(DWORD_PTR)&styles);
    SendMessageW(gBody,EM_SETSEL,(WPARAM)-1,-1);SendMessageW(gBody,EM_REPLACESEL,TRUE,(LPARAM)L" ");
    updateBodyAppearance();
    RemoveWindowSubclass(gBody,countStyleWrites,93);
    std::cout<<"Dense request load and edit (ms): "<<GetTickCount64()-start<<std::endl;
    check(!styles && second->body==toUtf8(denseBody+L" "),"large JSON edits synchronize without reformatting the document");
    SendMessageW(gBody,EM_UNDO,0,0);updateBodyAppearance();
    check(second->body==toUtf8(denseBody),"large request edits remain undoable");
    setText(gBody,L"{");
    formatCurrentJson(false);
    const auto deep = wstring(4096, L'[') + L"1" + wstring(4096, L']');
    setText(gBody,deep);
    formatCurrentJson(false);
    SendMessageW(gWindow, WM_TIMER, JSON_RECHECK_TIMER, 0);
    check(!selectedTab()->jsonRecheckPending && textOf(gValidation).find(L"8 MB") != wstring::npos &&
          textOf(gBody) == deep, "a pending syntax timer cannot clear an explicit expansion limit error");
    setText(gBody,L"{\r\n  \"中文\": tru");SendMessageW(gWindow,WM_TIMER,BODY_STYLE_TIMER,0);
    check(second->body==toUtf8(textOf(gBody)),"incomplete Unicode JSON remains editable and synchronized");
    const auto preComposition=second->body;
    gBodyImeComposing=true;SendMessageW(gBody,EM_SETSEL,(WPARAM)-1,-1);SendMessageW(gBody,EM_REPLACESEL,TRUE,(LPARAM)L"e");
    SendMessageW(gWindow,WM_TIMER,DIRTY_TIMER,0);
    check(second->body==preComposition && selectedTab()->bodyPending,"idle checks defer reading the IME composition");
    SendMessageW(gBody,EM_EXGETSEL,0,(LPARAM)&before);updateBodyAppearance();SendMessageW(gBody,EM_EXGETSEL,0,(LPARAM)&after);
    check(gBodyImeComposing&&before.cpMin==after.cpMin&&before.cpMax==after.cpMax,"body styling waits until IME composition finishes");
    SendMessageW(gBody,WM_IME_ENDCOMPOSITION,0,0);SendMessageW(gWindow,WM_TIMER,BODY_STYLE_TIMER,0);
    check(!gBodyImeComposing && !selectedTab()->bodyPending && second->body==toUtf8(textOf(gBody)),
          "body synchronization and styling resume after IME composition");

    SendMessageW(gBodyType,CB_SETCURSEL,4,0);SendMessageW(gWindow,WM_COMMAND,MAKEWPARAM(IDC_BODY_TYPE,CBN_SELCHANGE),(LPARAM)gBodyType);
    auto rawFormat=formatAt(L"中文");check(rawFormat.crTextColor==COLOR_PRIMARY&&!(rawFormat.dwEffects&CFE_BOLD),"Raw body mode clears JSON syntax coloring");
    const wstring raw=L"{\\rtf1\\ansi literal payload}\r\n中文";setText(gBody,raw);updateBodyAppearance();saveEditor();
    check(textOf(gBody)==raw&&second->body==toUtf8(raw),"Raw payloads containing an RTF header stay literal text");
    openRequest(request);openRequest(second);
    check(textOf(gBody)==raw&&!SendMessageW(gBody,EM_CANUNDO,0,0),"switching tabs preserves raw body data and does not mix undo histories");
    const wstring large(2*1024*1024+16,L'x');
    int streams=0;
    SetWindowSubclass(gBody,countBodyStreams,94,(DWORD_PTR)&streams);
    const auto loadStart=GetTickCount64();
    setText(gBody,large);updateBodyAppearance();
    std::cout<<"2 MiB request load (ms): "<<GetTickCount64()-loadStart<<"\n";
    RemoveWindowSubclass(gBody,countBodyStreams,94);
    check(!streams&&!SendMessageW(gBody,EM_CANUNDO,0,0)&&!SendMessageW(gBody,EM_GETMODIFY,0,0),
          "large plain requests load without incremental streaming or undo history");
    check(textOf(gBody)==large&&SendMessageW(gBody,EM_GETLIMITTEXT,0,0)==2*1024*1024,
          "loading an existing large body preserves all text and restores the interactive input limit");
    int reads = 0;
    const auto originalUrl = textOf(gUrl);
    SetWindowSubclass(gBody, countBodyReads, 91, (DWORD_PTR)&reads);
    setText(gUrl, L"http://127.0.0.1/big?item=1");
    SendMessageW(gWindow, WM_TIMER, DIRTY_TIMER, 0);
    RemoveWindowSubclass(gBody, countBodyReads, 91);
    check(!reads && second->body == toUtf8(large) && second->url == "http://127.0.0.1/big" &&
          second->query.size() == 1 && second->query[0].value == "1",
          "URL changes update query fields without re-reading a 2 MiB body");
    setText(gUrl, originalUrl);
    const wstring payload(2*1024*1024-16,L'x');
    setText(gBody,payload);
    SendMessageW(gWindow,WM_TIMER,DIRTY_TIMER,0);
    reads=0;
    SetWindowSubclass(gBody,countBodyReads,91,(DWORD_PTR)&reads);
    SendMessageW(gBody,EM_SETSEL,payload.size(),payload.size());
    for(int i=0;i<4;++i)SendMessageW(gBody,EM_REPLACESEL,TRUE,(LPARAM)L"y");
    check(!reads && selectedTab()->bodyPending && tabDirty(*selectedTab()) && second->body.size()==payload.size(),
          "typing in a 2 MiB body marks a draft without reading the entire editor on each keystroke");
    SendMessageW(gWindow,WM_TIMER,DIRTY_TIMER,0);
    SendMessageW(gWindow,WM_TIMER,DIRTY_TIMER,0);
    RemoveWindowSubclass(gBody,countBodyReads,91);
    check(reads==1 && !selectedTab()->bodyPending && second->body==toUtf8(payload+L"yyyy"),
          "idle synchronization reads the edited body exactly once");
    setText(gBody,L"latest draft");
    check(snapshotCurrent().body=="latest draft" && !selectedTab()->bodyPending,
          "immediate send and save-as-case snapshots include the most recent edit");
    setText(gBody,L"{\"payload\":\""+payload+L"\"}");
    const wstring largeCompact=textOf(gBody);formatCurrentJson(false);
    check(textOf(gBody)==L"{\r\n  \"payload\": \""+payload+L"\"\r\n}"&&SendMessageW(gBody,EM_GETLIMITTEXT,0,0)==2*1024*1024,
          "formatting near the input limit keeps the complete expanded JSON body");
    SendMessageW(gBody,EM_UNDO,0,0);check(textOf(gBody)==largeCompact,"large JSON formatting remains undoable without truncation");
    formatCurrentJson(false);
    check(!validateJsonBody(second->body.text(),JsonCheck::Send).empty(),"expanded JSON still respects the 2 MiB send limit");
    formatCurrentJson(true);
    check(textOf(gBody)==largeCompact && second->body==toUtf8(largeCompact) && selectedTab()->validation.empty() &&
          validateJsonBody(second->body.text(),JsonCheck::Send).empty() && SendMessageW(gBody,EM_GETLIMITTEXT,0,0)==2*1024*1024,
          "an expanded body over 2 MiB can be compressed and sent again without truncation");
    setText(gBody,raw);
    for(UINT dpi:{96u,144u,192u}){
        RECT proposed{0,0,MulDiv(1100,(int)dpi,96),MulDiv(760,(int)dpi,96)};
        SendMessageW(gWindow,WM_DPICHANGED,MAKEWPARAM(dpi,dpi),(LPARAM)&proposed);
        RECT bodyRect{},responseRect{};SendMessageW(gBody,EM_GETRECT,0,(LPARAM)&bodyRect);SendMessageW(gResponseBody,EM_GETRECT,0,(LPARAM)&responseRect);
        check(bodyRect.left==responseRect.left&&bodyRect.top==responseRect.top&&bodyRect.left>=px(10)&&bodyRect.top>=px(7),
              "request and response editor insets match at 100/150/200 percent DPI");
        SetFocus(gUrl);checkFlatEditorBorder(gBody);checkFlatEditorBorder(gResponseBody);
        SetFocus(gBody);checkFlatEditorBorder(gBody);
    }
    original.apply(*second);loadEditor();gDpi=originalDpi;SendMessageW(gWindow,WM_DPICHANGED,MAKEWPARAM(originalDpi,originalDpi),(LPARAM)&originalWindow);
    openRequest(request);
}
static void testImportPreparation() {
    std::atomic<bool> cancel{false};
    HttpResult result;
    result.transportSuccess = true;
    result.statusCode = 200;
    result.finalUrl = "https://redirected.test/swagger/doc.json";
    result.rawBody = R"({"openapi":"3.0.1","paths":{"/items":{"get":{}}}})";
    ImportDownload success;
    success.prepare(result, "https://original.test/api.json", cancel);
    check(success.error.empty() && success.plan.requests.size() == 1 &&
          success.plan.requests.front().url == "https://redirected.test/items",
          "worker prepares imports relative to the final URL without a target folder");
    ApiFolder target;
    SaveSelection imported;
    const auto added = applyOpenApiImport(target, success.plan, false, &imported.requests);
    check(added.added == 1 && imported.requests.size() == 1 &&
          imported.requests.count(target.requests.front()->id), "import includes the new request in the transaction");
    imported.requests.clear();
    const auto skipped = applyOpenApiImport(target, success.plan, false, &imported.requests);
    check(skipped.skipped == 1 && imported.requests.empty(), "skipped conflicts leave drafts out of the transaction");
    const auto overwritten = applyOpenApiImport(target, success.plan, true, &imported.requests);
    check(overwritten.overwritten == 1 && imported.requests.size() == 1 && imported.requests.count(target.requests.front()->id),
          "confirmed import overwrite saves the corresponding request");
    result.truncated = true;
    ImportDownload tooLarge;
    tooLarge.prepare(result, {}, cancel);
    check(!tooLarge.error.empty() && tooLarge.plan.requests.empty(), "worker rejects truncated documents");
    result.statusCode = 404;
    ImportDownload missing;
    missing.prepare(result, {}, cancel);
    check(missing.error.find(L"404") != wstring::npos && missing.plan.requests.empty(),
          "worker rejects unsuccessful HTTP responses before parsing");
    cancel = true;
    ImportDownload stopped;
    stopped.prepare(result, {}, cancel);
    check(stopped.cancelled && stopped.error.empty() && stopped.plan.requests.empty(),
          "cancellation takes precedence over a late HTTP error");
}

static void testCaseParameterNotes(ApiRequest* request) {
    const auto original=gSavedContent.requests.at(request->id);
    request->url="https://example.invalid/items";
    request->query={{true,"tag","a"},{false,"tag","b","number","unused"},{true,"tag","b","number","B"}};
    request->headers={{true,"X-Test","1","string","old"}};
    request->bodyType="Multipart Form Data";
    request->formFields={{true,"part","value","string","old"}};
    gSavedContent.requests.at(request->id)=RequestContent::from(*request);
    openRequest(request);
    const auto tab=selectedTab();
    auto* done=new HttpCompletion();
    done->tab=tab;
    done->request=snapshotCurrent();
    done->result.transportSuccess=true;
    done->result.statusCode=200;
    done->result.statusText=L"OK";
    done->result.rawBody=R"({"id":1})";
    done->result.prettyBody=R"({ "id": 1 })";
    done->result.headers={{true,"X-Result","ok"}};
    SendMessageW(gWindow,WM_HTTP_DONE,(WPARAM)done,0);
    check(!tabDirty(*tab),"receiving a response leaves the original request clean");

    // A URL-created row has no type until the first cell commit fills in string.
    editListCell(0,4,true);
    setText(gCellEditor,L"A");
    check(matchesResponse(*tab,snapshotCurrent()) && tabDirty(*tab) && request->query[0].description=="A",
          "editing a query note marks the request dirty but keeps its response eligible for Save Case");
    selectEditorPage(1);
    editListCell(0,4,true);
    setText(gCellEditor,L"请求头说明");
    selectEditorPage(2);
    editListCell(0,4,true);
    setText(gCellEditor,L"表单说明");
    const auto current=snapshotCurrent();
    auto draft=captureCaseDraft(*tab,matchesResponse(*tab,current));
    check(draft->query[0].description=="A" && draft->headers[0].description=="请求头说明" &&
          draft->formFields[0].description=="表单说明" && draft->responseSummary==toUtf8(tab->responseSummary) &&
          draft->responseBody.raw()==R"({"id":1})" && draft->responseBody.formatted()==R"({ "id": 1 })" &&
          sameEntries(draft->responseHeaders,tab->responseHeaders),
          "Save Case includes new descriptions, response status, headers and both bodies");
    auto changed=current;
    changed.formFields[0].type="file";
    check(!matchesResponse(*tab,changed),"switching a multipart field from text to file invalidates the response");
    changed=current;
    changed.headers[0].value="2";
    check(!matchesResponse(*tab,changed),"changing a request header invalidates the response");
    changed=current;
    changed.query[1].enabled=true;
    check(!matchesResponse(*tab,changed),"enabling an additional query row invalidates the response");

    selectEditorPage(0);
    setText(gUrl,L"https://example.invalid/items?tag=b&tag=a");
    check(entryCellText(0,4)==L"B" && entryCellText(0,3)==L"number" &&
          entryCellText(1,4)==L"unused" && !ListView_GetCheckState(gKvList,1) &&
          entryCellText(2,4)==L"A" && sameEntries(readEntryList(gKvList),request->query),
          "reordered duplicate query notes follow the values in both Params and the model");
    draft=captureCaseDraft(*tab,matchesResponse(*tab,snapshotCurrent()));
    check(draft->responseSummary.empty() && draft->responseHeaders.empty() && draft->responseBody.raw().empty(),
          "a changed duplicate query order saves only the request");
    gSavedContent.requests.at(request->id)=original;
    const int previousChoice=closeChoice;
    closeChoice=IDNO;
    closeTab(gSelectedTab);
    closeChoice=previousChoice;
    check(original.matches(*request) && !workspaceDirty(),"discard restores the request after the note checks");
}

static void testBackgroundResponse(ApiRequest* request, ApiRequest* other, ApiRequestCase* item) {
    const int previousChoice=closeChoice;
    closeChoice=IDNO;
    openRequest(request,item);
    const auto tab=selectedTab();
    std::promise<void> releaseRead;
    const auto gate=releaseRead.get_future().share();
    std::atomic<int> reads=0, skipped=0;
    tab->responseBody=ResponseBody::deferred([&](string& raw,string& formatted){
        ++reads;
        gate.wait_for(std::chrono::seconds(3));
        raw="raw response";
        formatted="pretty response";
        return true;
    });
    gResponsePage=1;
    showResponsePage();
    check(!gResponseRead.running() && !reads,"opening Headers does not start a SQLite body read");
    gResponsePage=0;
    showResponsePage();
    tab->rawView=true;
    showResponsePage();
    showResponseFind(true);
    setText(gResponseFindEdit,L"读取");
    check(gResponseRead.running() && !gResponseRead.ready() && !gResponseView.owner.lock() &&
          responseText().find(L"正在读取")!=wstring::npos && gResponseSearch.matches().empty(),
          "mode and find controls stay responsive without indexing a loading message");
    setText(gResponseFindEdit,L"raw");
    openRequest(other);
    selectedTab()->responseBody=ResponseBody::deferred([&](string&,string&){++skipped;return false;});
    showResponsePage();
    openRequest(request,item);
    releaseRead.set_value();
    waitForReads();
    check(reads==1 && !skipped && gResponseView.matches(tab) && tab->responseBody.pending() &&
          responseText()==L"raw response" && gResponseSearch.matches().size()==1,
          "rapid switches coalesce reads and restore the latest mode and query on completion");
    showResponseFind(false);

    tab->responseBody=ResponseBody::deferred([](string& raw,string&){raw="stale";return true;});
    showResponsePage();
    tab->responseBody=ResponseBody::deferred([](string& raw,string&){raw="new revision";return true;});
    showResponsePage();
    waitForReads();
    check(responseText()==L"new revision" && gResponseView.matches(tab),
          "a superseded read starts only the currently requested revision");
    tab->responseBody=ResponseBody::deferred([](string&,string&){return false;});
    showResponsePage();
    finish(tab,true);
    waitForReads();
    check(responseText()==LR"({"new":true})" && gResponseView.matches(tab) && !tab->responseRequest,
          "a case keeps the new HTTP response without retaining the send snapshot or late SQLite error");
    tab->responseBody=ResponseBody::deferred([](string& raw,string&){raw="closed";return true;});
    showResponsePage();
    closeTab(gSelectedTab);
    waitForReads();
    check(selectedTab()->request==other && skipped==1 && responseText().find(L"无法读取")!=wstring::npos,
          "closing a tab with an outstanding read resolves the remaining tab only");
    closeTabRange(gSelectedTab,IDM_TAB_CLOSE_ALL);
    closeChoice=previousChoice;
    check(gTabs.empty() && !workspaceDirty(),"discarding a read in progress leaves the workspace clean");
}

static void testScopedSaving(ApiRequest* request, ApiRequest* second, ApiRequestCase* item) {
    const auto original = gSavedContent;
    const auto previousSave = gServices.saveChanges;
    const int previousChoice = closeChoice;
    std::vector<string> requests, cases;
    bool reject = false;
    DWORD writerThread=0;
    std::promise<void> allowWrite;
    auto gate=allowWrite.get_future().share();
    gServices.saveChanges = [&](const AppData&, const SaveDelta& delta) {
        writerThread=GetCurrentThreadId();
        gate.wait_for(std::chrono::seconds(2));
        requests.clear();
        cases.clear();
        for (const auto* row : delta.requests) requests.push_back(row->id);
        for (const auto& change : delta.cases) cases.push_back(change.row->id);
        return reject ? WorkspaceSave::Failed : WorkspaceSave::Saved;
    };
    openRequest(request);
    const auto firstTab = selectedTab();
    setText(gUrl, L"https://example.test/first");
    openRequest(request, item);
    const auto caseTab = selectedTab();
    setText(gUrl, L"https://example.test/case");
    selectEditorPage(2);
    setText(gBody, L"pending case body");
    openRequest(second);
    check(caseTab->caseSnapshot->body == "pending case body" && !caseTab->bodyPending,
          "switching away flushes the current case without copying it into the next request");
    setText(gUrl, L"https://example.test/second");
    selectEditorPage(2);
    setText(gBody, LR"({"lastEdit":true})");
    SendMessageW(gSave, BM_CLICK, 0, 0);
    check(gPendingSave && textOf(gSave)==L"保存中","Save returns while the writer waits for the backup");
    setText(gBody,L"edited during backup");
    allowWrite.set_value();
    finishSave();
    check(writerThread!=GetCurrentThreadId() && tabDirty(*selectedTab()) &&
          textOf(gBody)==L"edited during backup" && textOf(gSave)!=L"已保存",
          "background completion leaves newer edits dirty and the editor usable");
    setText(gBody,LR"({"lastEdit":true})");
    saveEditor();
    updateDirtyStatus();
    check(gSavedContent.requests.at(second->id).body == R"({"lastEdit":true})" && !selectedTab()->bodyPending,
          "saving immediately after editing flushes the last body change before planning the transaction");
    check(requests == std::vector<string>{second->id} && cases.empty() && !tabDirty(*selectedTab()) &&
          firstTab->displayedDirty && caseTab->displayedDirty && workspaceDirty() &&
          original.requests.at(request->id) == gSavedContent.requests.at(request->id) &&
          original.cases.at(item->id).matches(*item), "Save commits only the active request and keeps both sibling drafts");
    openRequest(request, item);
    reject = true;
    setText(gBody, L"retry case body");
    check(!saveNow() && original.cases.at(item->id).matches(*item) && tabDirty(*caseTab) &&
          caseTab->caseSnapshot->url == "https://example.test/case" && caseTab->caseSnapshot->body=="retry case body",
          "failed case transaction leaves the original model and draft intact");
    reject = false;
    check(saveNow() && requests.empty() && cases == std::vector<string>{item->id} &&
          item->url == "https://example.test/case" && item->body=="retry case body" && !tabDirty(*caseTab) && tabDirty(*firstTab),
          "retrying a case leaves its parent request dirty");

    openRequest(second);
    setText(gUrl, L"https://example.test/another");
    closeChoice = IDYES;
    closeTab(0);
    check(requests == std::vector<string>{request->id} && cases.empty() &&
          selectedTab()->request == second && tabDirty(*selectedTab()) && gTabs.size() == 2,
          "saving an inactive tab on close does not commit the selected tab");
    openRequest(request, item);
    setText(gUrl, L"https://example.test/another-case");
    SendMessageW(gWindow, WM_COMMAND, IDM_SAVE_ALL, 0);
    finishSave();
    check(requests == std::vector<string>{second->id} && cases == std::vector<string>{item->id} &&
          !workspaceDirty(), "explicit Save All submits all pending tabs");

    const auto oldReader=gServices.storedResponse;
    std::atomic<int> loads=0;
    const DWORD uiThread=GetCurrentThreadId();
    std::atomic<DWORD> readerThread=0;
    std::promise<void> allowCompare;
    const auto compareGate=allowCompare.get_future().share();
    gServices.storedResponse=[&](const string&){
        return ResponseBody::deferred([&](string& raw,string&){
            readerThread=GetCurrentThreadId();
            if(loads!=0 && readerThread!=uiThread)compareGate.wait_for(std::chrono::seconds(2));
            ++loads;raw="on disk";return true;
        });
    };
    selectedTab()->responseBody=ResponseBody("on disk");
    SendMessageW(gSave,BM_CLICK,0,0);
    selectedTab()->responseBody=ResponseBody("arrived during save");
    finishSave();
    check(item->responseBody.pending() && gSavedContent.cases.at(item->id).responseBody.pending() &&
          selectedTab()->responseBody.raw()=="arrived during save" && tabDirty(*selectedTab()),
          "a newer HTTP response stays dirty while the committed response is deferred");
    selectedTab()->responseBody=item->responseBody;
    loads=0;
    showResponsePage();showResponsePage();
    waitForReads();
    check(loads==1 && readerThread!=uiThread && responseText()==L"on disk" && selectedTab()->responseBody.pending() &&
          !tabDirty(*selectedTab()),"rendering loads a saved response once without pinning it in the tab");
    const auto savedReader=item->responseBody;
    caseTab->responseBody=ResponseBody("on disk");
    caseTab->responseSummary=L"200 OK    73 ms";
    SendMessageW(gWindow,WM_COMMAND,IDM_SAVE_ALL,0);
    check(gPendingSave && loads==1 && textOf(gSave)==L"保存中",
          "Save All returns before comparing a new response with the saved revision");
    setText(gBody,L"newer draft during comparison");
    allowCompare.set_value();
    check(finishSave() && loads==2 && readerThread==writerThread && readerThread!=uiThread &&
          cases==std::vector<string>{item->id} && item->responseSummary=="200 OK    73 ms" &&
          item->responseBody.pending() && item->responseBody.sameSnapshot(savedReader) &&
          caseTab->responseBody.pending() && gSavedContent.cases.at(item->id).responseBody.pending() &&
          tabDirty(*caseTab) && textOf(gBody)==L"newer draft during comparison",
          "the writer compares old bytes, preserves the lazy reader on timing changes and keeps newer edits");
    setText(gBody,toWide(item->body.text()));saveEditor();
    caseTab->responseBody=ResponseBody("on disk");
    updateDirtyStatus();
    check(loads==2 && tabDirty(*caseTab),"dirty indicators never read a pending SQLite response");
    SendMessageW(gSave,BM_CLICK,0,0);
    check(finishSave() && cases.empty() && loads==3 && readerThread!=uiThread &&
          caseTab->responseBody.sameSnapshot(savedReader) && !tabDirty(*caseTab) &&
          !item->responseBody.residentBytes() && !caseTab->responseBody.residentBytes(),
          "saving an exact replay reuses the original reader without updating SQLite");
    reject=true;
    caseTab->responseBody=ResponseBody("on disk");
    caseTab->responseSummary=L"200 OK    81 ms";
    SendMessageW(gSave,BM_CLICK,0,0);
    check(!finishSave() && item->responseSummary=="200 OK    73 ms" &&
          gSavedContent.cases.at(item->id).responseBody.sameSnapshot(savedReader) &&
          caseTab->responseBody.residentBytes()>0 && tabDirty(*caseTab),
          "a failed background write leaves the submitted response in the draft");
    reject=false;
    SendMessageW(gSave,BM_CLICK,0,0);
    check(finishSave() && item->responseSummary=="200 OK    81 ms" &&
          caseTab->responseBody.sameSnapshot(savedReader) && !tabDirty(*caseTab),
          "retry releases the draft body only after a successful commit");

    int duplicateReads=0;
    gServices.storedResponse=[&](const string&){
        return ResponseBody::deferred([&](string& raw,string&){
            ++duplicateReads;raw="updated response";return true;
        });
    };
    caseTab->responseBody=ResponseBody("updated response");
    SendMessageW(gSave,BM_CLICK,0,0);
    openRequest(request);
    duplicateSelectedTab();
    auto* duplicate=selectedTab()->request;
    const auto duplicateIndex=gSelectedTab;
    check(!gPendingSave && duplicate!=request && duplicate->cases.size()==1 &&
          duplicate->cases[0]->responseBody.pending() && !duplicateReads &&
          duplicate->cases[0]->responseBody.sameSnapshot(item->responseBody) &&
          !item->responseBody.sameSnapshot(savedReader),
          "Ctrl+D uses the latest committed case snapshot without reading its response");
    openRequest(duplicate,duplicate->cases[0].get());
    waitForReads();
    check(duplicateReads==1 && responseText()==L"updated response" &&
          duplicate->cases[0]->responseBody.pending() && item->responseBody.pending(),
          "opening a duplicated case resolves only its view and leaves both models deferred");
    closeChoice=IDNO;
    closeTab(duplicateIndex);
    openRequest(request,item);
    waitForReads();
    check(!workspaceDirty(),"discarding the duplicate and its case does not change the original");
    gServices.storedResponse=oldReader;
    loads=0;
    selectedTab()->responseBody=ResponseBody::deferred([&](string& raw,string& pretty){
        if(++loads==1)return false;
        raw.assign(3*1024*1024,'r');pretty.assign(1536*1024,'p');return true;
    });
    showResponsePage();
    waitForReads();
    check(responseText().find(L"无法读取")!=wstring::npos && !gResponseView.owner.lock(),
          "an unavailable response shows a retryable message rather than stale data");
    showResponsePage();
    waitForReads();
    check(gResponseView.body.residentBytes()>4*1024*1024 && loads==2,
          "retry loads the same deferred revision after a transient failure");
    selectedTab()->responseBody=item->responseBody;
    openRequest(second);
    check(!gCachedEditor && !gCachedView.body.residentBytes(),
          "an oversized pair of raw and formatted bodies is never kept in the spare view");
    auto parent=selectedTab();
    const auto count=second->cases.size();
    parent->responseRequest=std::make_unique<RequestSnapshot>(snapshotCurrent());
    parent->responseSummary=L"200 OK";
    parent->responseBody=ResponseBody("saved response");
    parent->responseHeaders={{true,"X-Result","original"}};
    showPendingRequest(*parent);
    auto captured=captureCaseDraft(*parent,matchesResponse(*parent,snapshotCurrent()));
    // A different request completes while the user is naming the original case.
    finish(parent,true,false,201);
    TreeRedrawProbe probe;SetWindowSubclass(gTree,observeTreeRedraw,72,(DWORD_PTR)&probe);
    reject=true;
    saveCaseDraft(parent,L"retry draft",std::move(captured));
    auto draft=selectedTab()->requestCase;
    auto draftRow=findTreeValue(NodeRef::Kind::Case,draft);
    check(parent->statusCode==201 && draft && draft->url==second->url && draft->responseSummary=="200 OK" &&
          draft->responseBody.raw()=="saved response" && draft->responseHeaders.size()==1 &&
          draft->responseHeaders.front().value=="original",
          "Save Case keeps the response matched before a new result arrived during naming");
    check(draft && tabDirty(*selectedTab()) && second->cases.size()==count+1 &&
          draft->name=="retry draft" && draft->responseBody.raw()=="saved response" && gSaveFailed,
          "failed Save Case opens an unsaved case with its name and response intact");
    reject=false;
    check(draft && saveNow() && !tabDirty(*selectedTab()) && second->cases.size()==count+1 &&
          gSavedContent.cases.count(draft->id),"Save retries the original case ID without creating a duplicate");
    check(!probe.resets && probe.inserts==1 && draftRow && findTreeValue(NodeRef::Kind::Case,draft)==draftRow,
          "failed Save Case inserts the draft once and retry keeps its sidebar row");
    probe={};
    openRequest(second);reject=true;
    saveCaseDraft(parent,L"discard draft",captureCaseDraft(*parent,false));
    closeChoice=IDNO;closeTab(gSelectedTab);
    check(second->cases.size()==count+1 && !probe.resets && probe.inserts==1 && probe.deletes==1 &&
          findTreeValue(NodeRef::Kind::Case,draft)==draftRow,"discard removes only the failed case draft and its sidebar row");
    RemoveWindowSubclass(gTree,observeTreeRedraw,72);
    reject=false;gSaveFailed=false;

    // Restore the shared fixture without touching the legacy JSON test file.
    closeTabRange(gSelectedTab, IDM_TAB_CLOSE_ALL);
    second->cases.resize(count);
    rebuildTree();
    original.requests.at(request->id).apply(*request);
    original.requests.at(second->id).apply(*second);
    original.cases.at(item->id).apply(*item);
    gSavedContent = original;
    gServices.saveChanges = previousSave;
    closeChoice = previousChoice;
    updateDirtyStatus();
}

static void testAsyncDiagnostics(ApiRequest* request, ApiRequest* other) {
    const auto previousSave = gServices.saveChanges;
    const int previousChoice = closeChoice;
    openRequest(request);
    const auto tab = selectedTab();
    const int width = gData.sidebarWidth;
    DWORD writer = 0;
    int submittedWidth = 0;
    bool empty = false, reject = true;
    gServices.saveChanges = [&](const AppData& layout, const SaveDelta& delta) {
        writer = GetCurrentThreadId();
        empty = delta.empty();
        submittedWidth = layout.sidebarWidth;
        return reject ? WorkspaceSave::Failed : WorkspaceSave::Saved;
    };

    showPendingRequest(*tab);
    SendMessageW(gSave, BM_CLICK, 0, 0);
    const bool pending = gPendingSave && textOf(gSave) == L"保存中";
    gData.sidebarWidth = width + 1;
    const bool saved = finishSave();
    check(pending && !saved && empty && writer != GetCurrentThreadId() && submittedWidth == width,
          "an unchanged save checks the workspace off the UI thread with its own layout snapshot");
    const auto failure = textOf(gValidation);
    finish(tab, true, false, 201);
    check(failure.find(L"保存失败") == 0 && textOf(gValidation) == failure && tab->statusCode == 201,
          "a successful HTTP response leaves a newer save error visible");
    writer = 0;
    reject = false;
    SendMessageW(gWindow, WM_COMMAND, IDM_SAVE_ALL, 0);
    const bool retryPending = gPendingSave != nullptr;
    const bool retried = finishSave();
    check(retryPending && retried && empty && writer && writer != GetCurrentThreadId() &&
          submittedWidth == width + 1 && textOf(gValidation).empty() && !gSaveFailed,
          "Save All retries a layout-only write in the background and clears the save error");
    gData.sidebarWidth = width;
    gServices.saveChanges = previousSave;

    selectEditorPage(2);
    selectBodyType(1);
    for (int result : {200, 0, -1}) {
        showPendingRequest(*tab);
        setText(gBody, L"{");
        formatCurrentJson(false);
        const auto error = textOf(gValidation);
        if (result == 0) openRequest(other);
        finish(tab, result == 200, result == -1);
        if (result == 0) {
            check(textOf(gValidation).empty(), "background completion leaves the active editor alone");
            openRequest(request);
        }
        check(!error.empty() && textOf(gValidation) == error && tab->jsonCheck == JsonCheck::Format &&
              !tab->sending && (result != 200 || tab->statusCode == 200),
              "success, failure and cancellation preserve validation for a newer JSON draft");
        SendMessageW(gBody, EM_SETSEL, 0, -1);
        SendMessageW(gBody, EM_REPLACESEL, TRUE, (LPARAM)L"{}");
        SendMessageW(gWindow, WM_TIMER, JSON_RECHECK_TIMER, 0);
        check(tab->jsonCheck == JsonCheck::None && tab->validation.empty() &&
              textOf(gValidation) == (result == 0 ? L"模拟连接失败" : L""),
              "correcting the draft restores only the current transport error");
    }
    closeChoice = IDNO;
    closeTabRange(gSelectedTab, IDM_TAB_CLOSE_ALL);
    closeChoice = previousChoice;
    check(!workspaceDirty(), "discarding the diagnostic fixture restores the workspace");
}

static void testQueuedSaving(ApiRequest* first,ApiRequest* second,ApiRequestCase* item) {
    const auto original=gSavedContent;
    const auto previousSave=gServices.saveChanges;
    const int previousChoice=closeChoice;
    openRequest(second);

    // A finished worker still counts as pending until its timer is processed.
    // The next clicks need their own layout snapshot and catalog check.
    const int width=gData.sidebarWidth;
    std::vector<int> widths;
    gServices.saveChanges=[&](const AppData& layout,const SaveDelta& delta){
        if(!delta.empty())return WorkspaceSave::Failed;
        widths.push_back(layout.sidebarWidth);
        return widths.size()==3 ? WorkspaceSave::Conflict : WorkspaceSave::Saved;
    };
    SendMessageW(gSave,BM_CLICK,0,0);
    if(gPendingSave)gPendingSave->work.wait();
    const int step=width>230 ? -1 : 1;
    gData.sidebarWidth=width+step;
    SendMessageW(gSave,BM_CLICK,0,0);
    gData.sidebarWidth=width+2*step;
    SendMessageW(gSave,BM_CLICK,0,0);
    SendMessageW(gWindow,WM_COMMAND,IDM_SAVE_ALL,0);
    gData.sidebarWidth=width;
    closeChoice=IDCANCEL;
    const bool succeeded=finishSave();
    closeChoice=previousChoice;
    check(widths==std::vector<int>{width,width+2*step,width+2*step},
          "layout-only saves coalesce by scope and capture the last submitted width");
    check(!succeeded && gSaveFailed && !gPendingSave && gQueuedSaves.empty() && gSavedContent==original,
          "queued Save All still reports a catalog conflict without row or layout changes");

    std::promise<void> release;
    const auto gate=release.get_future().share();
    std::vector<string> written;
    gServices.saveChanges=[&](const AppData&,const SaveDelta& delta){
        if(gate.wait_for(std::chrono::seconds(2))!=std::future_status::ready)return WorkspaceSave::Failed;
        for(auto* r:delta.requests)written.push_back(r->id+"="+r->body.text());
        for(const auto& c:delta.cases)written.push_back(c.row->id+"="+c.row->body.text());
        return WorkspaceSave::Saved;
    };
    auto submit=[](const wchar_t* body){
        setText(gBody,body);
        SendMessageW(gSave,BM_CLICK,0,0);
    };
    selectEditorPage(2);
    submit(L"first");
    submit(L"replaced");
    submit(L"last submitted");
    check(gPendingSave && gQueuedSaves.size()==1 && textOf(gSave)==L"保存中" &&
          gSavedContent==original,"rapid saves coalesce while the first writer is blocked");
    setText(gBody,L"later edit");
    openRequest(first,item);
    selectEditorPage(2);
    submit(L"case submission");
    setText(gBody,L"case after save");
    check(gQueuedSaves.size()==2 && !finishSave(false),
          "switching tabs queues a separate snapshot without waiting on the previous writer");
    release.set_value();
    if(gPendingSave)gPendingSave->work.wait();
    SendMessageW(gWindow,WM_TIMER,SAVE_CHECK_TIMER,0);
    check(gPendingSave && gQueuedSaves.size()==1 && gSavedContent.requests.at(second->id).body=="first",
          "one timer callback accepts one snapshot and starts the next writer");
    const bool drained=finishSave();
    check(drained && !gPendingSave && gQueuedSaves.empty() &&
          written==std::vector<string>{second->id+"=first",second->id+"=last submitted",item->id+"=case submission"} &&
          gSavedContent.requests.at(second->id).body=="last submitted" && item->body=="case submission" &&
          second->body=="later edit" && textOf(gBody)==L"case after save" && tabDirty(*selectedTab()),
          "queued saves honor submission order, tab scope and edits made after each click");

    // The first save of a new case must create its parent, but later saves
    // of that same case must not pick up unrelated edits to the parent.
    openRequest(second);
    submit(L"another save");
    auto& requests=gData.folders.front()->requests;
    auto* copy=requests.emplace_back(cloneRequest(*first)).get();
    const auto originalUrl=copy->url;
    auto* child=copy->cases.front().get();
    rebuildTree();
    openRequest(copy,child);
    selectEditorPage(2);
    submit(L"create parent");
    openRequest(copy);
    setText(gUrl,L"https://example.test/parent-draft");
    openRequest(copy,child);
    submit(L"save only child");
    check(finishSave() && gSavedContent.requests.at(copy->id).url==originalUrl &&
          copy->url=="https://example.test/parent-draft" && child->body=="save only child",
          "queued case saves never overwrite the original implicit parent snapshot with a later draft");
    openRequest(first,item);
    std::atomic<int> calls{0};
    gServices.saveChanges=[&](const AppData&,const SaveDelta&){
        ++calls;
        return WorkspaceSave::BackupFailed;
    };
    submit(L"failure");
    submit(L"retry manually");
    check(!finishSave() && calls==1 && !gPendingSave && gQueuedSaves.empty() && gSaveFailed &&
          textOf(gBody)==L"retry manually" && item->body=="case submission" && tabDirty(*selectedTab()),
          "a failed predecessor stops all dependent writes and leaves the newest drafts available");
    closeChoice=IDNO;
    closeTabRange(gSelectedTab,IDM_TAB_CLOSE_ALL);
    closeChoice=previousChoice;
    requests.pop_back();
    rebuildTree();
    original.requests.at(second->id).apply(*second);
    original.cases.at(item->id).apply(*item);
    gSavedContent=original;
    gServices.saveChanges=previousSave;
    gSaveFailed=false;
    updateDirtyStatus();
}

static void testMoveDestinations() {
    AppData data;
    auto& root=*data.folders.emplace_back(std::make_unique<ApiFolder>());
    root.name="项目";
    check(!hasMoveDestination(data) && moveDestinations(data,&root).empty(),
          "a single folder has no move target");
    for(const char* name:{"测试","生产"}){
        auto& child=*root.children.emplace_back(std::make_unique<ApiFolder>());
        child.name=name;
        child.children.emplace_back(std::make_unique<ApiFolder>())->name="用户";
    }
    const auto* source=root.children.front().get();
    auto targets=moveDestinations(data,source);
    check(hasMoveDestination(data) && targets.size()==4 && targets[0].folder==&root &&
          targets[1].folder==source->children.front().get() && targets[1].label==L"项目 / 测试 / 用户" &&
          targets[3].label==L"项目 / 生产 / 用户" &&
          std::none_of(targets.begin(),targets.end(),[&](const FolderChoice& c){return c.folder==source;}),
          "one root enables moving to descendants and distinguishes identically named subfolders");
}

static void testConflictExport(ApiRequest* request,ApiRequest* second,ApiRequestCase* item) {
    const auto services=gServices;
    const auto previousChoice=closeChoice;
    const auto savedCase=CaseContent::from(*item);
    openRequest(second);
    setText(gUrl,L"https://example.test/unsaved");
    openRequest(request,item);
    selectEditorPage(2);
    setText(gBody,L"pending edit");
    std::vector<ConflictCopyMode> modes;
    bool writeFailed=false;
    gServices.exportConflictCopy=[&](const AppData& data,ConflictCopyMode mode)->ConflictCopyResult{
        modes.push_back(mode);
        check(&data==&gData && item->body=="pending edit" && second->url=="https://example.test/unsaved",
              "conflict export includes the active editor and other unsaved tabs");
        if(writeFailed)return {};
        if(mode==ConflictCopyMode::Complete)return {{},{item->id}};
        return {L"data.json.drafts-test.json",{item->id}};
    };
    static bool acceptPartial;
    static wstring notice;
    gServices.showTaskDialog=[](const TASKDIALOGCONFIG* config,int* choice,int*,BOOL*)->HRESULT{
        if(!config->cButtons){
            notice=config->pszContent;
            *choice=IDOK;
        }else if(wstring(config->pButtons[0].pszButtonText)==L"导出草稿"){
            check(config->nDefaultButton==IDCANCEL,"partial export requires an explicit choice");
            *choice=acceptPartial?IDYES:IDCANCEL;
        }else *choice=IDYES;
        return S_OK;
    };
    acceptPartial=false;
    offerConflictCopy();
    check(modes==std::vector<ConflictCopyMode>{ConflictCopyMode::Complete} &&
          savedCase.matches(*item) && selectedTab()->caseSnapshot->body=="pending edit" &&
          workspaceDirty(),"declining partial export preserves the original case and draft");
    modes.clear();
    acceptPartial=true;
    offerConflictCopy();
    check(modes==std::vector<ConflictCopyMode>{ConflictCopyMode::Complete,ConflictCopyMode::Drafts} &&
          notice.find(L"MissingResponseCaseIds")!=wstring::npos && notice.find(L"drafts-test.json")!=wstring::npos &&
          savedCase.matches(*item) && workspaceDirty(),"partial export reports missing bodies and leaves edits dirty");
    modes.clear();
    writeFailed=true;
    offerConflictCopy();
    check(modes==std::vector<ConflictCopyMode>{ConflictCopyMode::Complete} &&
          notice.find(L"目录权限")!=wstring::npos && savedCase.matches(*item),
          "a file write error does not trigger an incomplete export");
    gServices=services;
    closeChoice=IDNO;
    closeTabRange(gSelectedTab,IDM_TAB_CLOSE_ALL);
    closeChoice=previousChoice;
    check(gTabs.empty()&&!workspaceDirty(),"discard after conflict export restores the saved workspace");
}

static void testCachedConflictExport(ApiRequest* request, ApiRequest* second, ApiRequestCase* item) {
    // Two real SQLite sessions. Only the first window has seen the old bytes.
    const auto path = testDataPath + L".cached.json";
    const auto savedBody = item->responseBody;
    const string raw = string("raw\0", 4) + "原文";
    const string pretty = string(STYLE_LIMIT + 1, 'p') + string("\r\n\0end", 6);
    item->responseBody = ResponseBody(raw, pretty);
    const bool seeded = saveAppDataToPath(gData, path);
    item->responseBody = savedBody;
    SqliteWorkspace first(path), other(path);
    AppData loaded, changed;
    if (!seeded || first.load(loaded) != WorkspaceLoad::Loaded || other.load(changed) != WorkspaceLoad::Loaded) {
        check(false, "two sessions open the isolated conflict export fixture");
        return;
    }
    const auto services = gServices;
    const auto previousChoice = closeChoice;
    const auto previousFailure = gSaveFailed;
    auto& baseline = gSavedContent.cases.at(item->id);
    const auto previousBaseline = baseline.responseBody;
    baseline.responseBody = item->responseBody = first.storedResponse(item->id);
    openRequest(request, item);
    const auto tab = selectedTab();
    waitForReads();
    check(gResponseView.matches(tab) && responseText().find(L"\u2400end") != wstring::npos,
          "the old formatted response is visible with the display-only NUL symbol");

    const auto before = WorkspaceContent::from(changed);
    auto& remote = *changed.folders.front()->requests.front()->cases.front();
    remote.responseBody = ResponseBody("changed elsewhere");
    const auto delta = planSave(changed, before, {false, {}, {remote.id}});
    auto stale = tab->responseBody;
    check(other.saveChanges(changed, delta) == WorkspaceSave::Saved && stale.pending() && !stale.load(),
          "an external write makes the first window's versioned reader unavailable");

    const string draftUrl = "https://example.test/cached-draft";
    const auto includesOriginal = [&](const ConflictCopyResult& result) {
        AppData exported;
        if (result.path.empty() || !result.missingResponseIds.empty() ||
            !loadAppDataFromPath(result.path, exported)) return false;
        const auto& row = *exported.folders.front()->requests.front()->cases.front();
        return row.id == item->id && row.url == draftUrl && row.responseBody.raw() == raw &&
               row.responseBody.formatted() == pretty;
    };
    bool deferredSave = false;
    ConflictCopyResult complete;
    gServices.saveChanges = [&](const AppData& data, const SaveDelta& changes) {
        deferredSave = changes.cases.size() == 1 && changes.cases.front().row->responseBody.pending();
        return first.saveChanges(data, changes);
    };
    gServices.exportConflictCopy = [&](const AppData& data, ConflictCopyMode mode) {
        auto result = first.exportConflictCopy(data, mode);
        if (mode == ConflictCopyMode::Complete) complete = result;
        return result;
    };
    closeChoice = IDYES;
    setText(gUrl, toWide(draftUrl));
    SendMessageW(gSave, BM_CLICK, 0, 0);
    check(!finishSave() && deferredSave && includesOriginal(complete),
          "a conflicting background save exports the current view's exact raw and formatted bytes");
    openRequest(second);
    auto& clone = *second->cases.emplace_back(std::make_unique<ApiRequestCase>(*item));
    clone.id = newId();
    check(gCachedView.owner.lock() == tab && includesOriginal(exportDrafts(ConflictCopyMode::Drafts)) &&
          clone.responseBody.pending(),
          "the spare view also supplies an unopened copy sharing the same revision during draft export");
    second->cases.pop_back();
    check(tab->responseBody.pending() && item->responseBody.pending() && baseline.responseBody.pending() &&
          item->url != draftUrl && tab->caseSnapshot->url == draftUrl,
          "export keeps the model, baseline and dirty tab deferred and preserves the draft");

    // The case ID is the same, but this reader describes a different revision.
    tab->responseBody = ResponseBody::deferred([](string&, string&) { return false; }, item->id);
    const auto missing = exportDrafts(ConflictCopyMode::Complete);
    check(missing.path.empty() && missing.missingResponseIds == std::vector<string>{item->id},
          "an unrelated cached revision cannot hide a missing response");
    gServices = services;
    closeChoice = IDNO;
    closeTabRange(gSelectedTab, IDM_TAB_CLOSE_ALL);
    closeChoice = previousChoice;
    item->responseBody = savedBody;
    baseline.responseBody = previousBaseline;
    gSaveFailed = previousFailure;
    updateDirtyStatus();
}

static void runControllerTests() {
    testMoveDestinations();
    testImportPreparation();
    auto request=gData.folders[0]->requests[0].get();auto second=gData.folders[0]->requests[1].get();auto c=request->cases[0].get();
    check(!workspaceDirty(),"fixture starts clean");
    runSidebarSearchTests();
    runTreeExpansionTests(request,second);
    runCatalogTreeTests();
    runTabBodyRetentionTests(request,second);
    testDeferredBody(second);
    testImportedRawBody(second);
    runTreeDiscardRedrawTests(request);
    runRequestTabTests(request,second);
    runEntryTableTests(request);
    runUrlParamSyncTests(request,second);
    runRequestToolbarTests(request);
    runBodyEditorTests(request,second);
    const wstring savedVisibleUrl=textOf(gUrl);
    const size_t queryStart=savedVisibleUrl.find(L'?');
    const wstring visibleQuery=queryStart==wstring::npos?L"":savedVisibleUrl.substr(queryStart);
    setText(gUrl,L"http://127.0.0.1/edited"+visibleQuery);updateDirtyStatus();check(tabDirty(*selectedTab())&&gSaveStatus==L"未保存","URL edits immediately mark the tab and workspace dirty");
    TreeView_Expand(gTree,TreeView_GetRoot(gTree),TVE_COLLAPSE);check(saveCalls==0,"expanding or collapsing a folder never saves pending request edits");
    TreeView_Expand(gTree,TreeView_GetRoot(gTree),TVE_EXPAND);
    setText(gUrl,savedVisibleUrl);updateDirtyStatus();check(!workspaceDirty(),"restoring original URL clears dirty state");

    editListCell(0,1,true);setText(gCellEditor,L"changed");navigateEntry(false);
    check(gEditRow==0&&gEditColumn==2&&request->query[0].key=="changed","Tab commits and enters next column");
    setText(gCellEditor,L"discard-me");SendMessageW(gCellEditor,WM_KEYDOWN,VK_ESCAPE,0);
    check(request->query[0].value=="中文"&&!gCellEditor,"Escape restores the current cell only");
    editListCell(0,2,true);navigateEntry(false);check(gEditColumn==3,"Tab reaches type dropdown");navigateEntry(false);check(gEditColumn==4,"Tab leaves type dropdown for description");
    navigateEntry(false);check(gEditRow==1&&gEditColumn==1,"Tab continues onto the next row");navigateEntry(true);check(gEditRow==0&&gEditColumn==4,"Shift+Tab crosses rows backwards");commitCellEditor();
    openRequest(second);openRequest(request);check(request->query[0].key=="changed","switching tabs preserves committed edits");
    TreeRedrawProbe saveProbe;
    SetWindowSubclass(gTree, observeTreeRedraw, 93, (DWORD_PTR)&saveProbe);
    check(saveNow()&&!workspaceDirty(),"save all advances the baseline");
    check(saveProbe.resets == 0 && findTreeRequest(request),
          "saving editor fields keeps the unfiltered sidebar intact");
    const auto priorUrl = textOf(gUrl);
    setText(gUrl, L"http://127.0.0.1/only-for-save-search");
    setText(gSearch, L"only-for-save-search");
    refreshSidebar();
    check(findTreeRequest(request) != nullptr, "edited URL matches active search");
    const auto filteredItem = findTreeRequest(request);
    saveProbe = {};
    check(saveNow() && saveNow() && !saveProbe.resets && findTreeRequest(request) == filteredItem,
          "saving a visible draft twice preserves the existing filtered tree");
    setText(gUrl, priorUrl);
    saveProbe = {};
    check(saveNow() && saveProbe.resets == 0 && !findTreeRequest(request),
          "a URL leaving the filter hides the row without resetting the tree");
    setText(gSearch, L"test");
    SendMessageW(gWindow, WM_COMMAND, MAKEWPARAM(IDC_SEARCH, EN_CHANGE), (LPARAM)gSearch);
    setText(gSearch, L"127.0.0.1");
    SendMessageW(gWindow, WM_COMMAND, MAKEWPARAM(IDC_SEARCH, EN_CHANGE), (LPARAM)gSearch);
    check(!saveProbe.resets && gRenderedSearch == L"only-for-save-search",
          "typing multiple search terms defers tree refresh");
    saveProbe = {};
    SendMessageW(gWindow, WM_TIMER, SIDEBAR_SEARCH_TIMER, 0);
    const auto inserted=saveProbe.inserts;
    SendMessageW(gWindow, WM_TIMER, SIDEBAR_SEARCH_TIMER, 0);
    check(!saveProbe.resets && inserted>0 && saveProbe.inserts==inserted && !saveProbe.deletes &&
          gRenderedSearch == L"127.0.0.1" && findTreeRequest(request),
          "sidebar debounce renders only the most recent query once");
    setText(gSearch, L"new-draft-filter");
    SendMessageW(gSearch, WM_KEYDOWN, VK_DOWN, 0);
    check(gRenderedSearch == L"new-draft-filter" && !findTreeRequest(request),
          "keyboard navigation flushes a pending filter before selecting a result");
    setText(gUrl, L"http://127.0.0.1/new-draft-filter");
    saveProbe = {};
    check(saveNow() && !saveProbe.resets && findTreeRequest(request),
          "saving a newly matching URL reveals its previously hidden ancestors");
    setText(gUrl, priorUrl);
    check(saveNow() && !findTreeRequest(request), "filter hides a reverted URL");
    setText(gSearch, L"");
    refreshSidebar();
    saveProbe = {};
    const auto restoredRow=findTreeRequest(request);
    check(saveNow() && !saveProbe.resets && restoredRow && findTreeRequest(request)==restoredRow,
          "saving after a filter change keeps the restored sidebar rows");
    RemoveWindowSubclass(gTree, observeTreeRedraw, 93);
    openRequest(request,c);setText(gUrl,L"http://127.0.0.1/case-only");
    check(tabDirty(*selectedTab()),"case URL edits are tracked before switching tabs");
    check(saveNow()&&c->url=="http://127.0.0.1/case-only"&&request->url!=c->url&&c->id=="case","save updates existing case without changing its parent or identity");
    const auto saved=gSavedContent;setText(gUrl,L"http://127.0.0.1/retry");failSave=true;
    check(!saveNow()&&gSaveFailed&&gSavedContent==saved&&tabDirty(*selectedTab()),"failed save preserves the last successful baseline and dirty draft");
    SendMessageW(gWindow,WM_TIMER,SAVE_FEEDBACK_TIMER,0);
    check(textOf(gSave)==L"保存失败","a late success-feedback timer cannot hide the current save failure");
    AppData disk;check(loadAppDataFromPath(testDataPath,disk)&&disk.folders[0]->requests[0]->cases[0]->url=="http://127.0.0.1/case-only","failed save leaves the file unchanged");
    failSave=false;check(saveNow(true)&&!workspaceDirty()&&!gSaveFailed,"retry saves the retained case draft");
    check(textOf(gSave)==L"已保存","a successful retry confirms saving on the button");
    SendMessageW(gWindow,WM_TIMER,SAVE_FEEDBACK_TIMER,0);
    check(textOf(gSave)==L"保存","success feedback returns to the save action after its timer");

    auto tab=selectedTab();
    check(gRichEditModule!=nullptr,"response Rich Edit is available");
    tab->responseBody=testJsonResponse(R"({"first":1,"user_name":"hello-order-001 中文 \"引号\"","ok":true,"empty":null})");showResponsePage();
    check(uniformLineSpacing(gResponseBody,6),"formatted response JSON keeps Chinese and ASCII lines equally spaced");
    auto rendered=responseText();auto key=rendered.find(L"user_name");
    SendMessageW(gResponseBody,EM_SETSEL,(WPARAM)key,(LPARAM)(key+9));
    CHARFORMAT2W keyFormat{};keyFormat.cbSize=sizeof(keyFormat);SendMessageW(gResponseBody,EM_GETCHARFORMAT,SCF_SELECTION,(LPARAM)&keyFormat);
    check(keyFormat.crTextColor==RGB(29,78,160)&&(keyFormat.dwEffects&CFE_BOLD),"JSON keys have distinct bold syntax coloring");
    auto hello=rendered.find(L"hello");SendMessageW(gResponseBody,EM_SETSEL,(WPARAM)hello,(LPARAM)(hello+5));
    CHARFORMAT2W stringFormat{};stringFormat.cbSize=sizeof(stringFormat);SendMessageW(gResponseBody,EM_GETCHARFORMAT,SCF_SELECTION,(LPARAM)&stringFormat);
    check(stringFormat.crTextColor==RGB(21,128,61)&&!(stringFormat.dwEffects&CFE_BOLD),"JSON strings have separate coloring without bold");
    SetFocus(gResponseFind);SendMessageW(gResponseFind,BM_CLICK,0,0);SetFocus(gResponseFindEdit);setText(gResponseFindEdit,L"user_name");DWORD start=0,end=0;SendMessageW(gResponseBody,EM_GETSEL,(WPARAM)&start,(LPARAM)&end);
    check(rendered.substr(start,end-start)==L"user_name","search selects the exact word after multiple JSON line breaks");
    SendMessageW(gResponseFindClose,BM_CLICK,0,0);
    POINTL hit{};SendMessageW(gResponseBody,EM_POSFROMCHAR,(WPARAM)&hit,(LPARAM)(key+3));
    SendMessageW(gResponseBody,WM_LBUTTONDBLCLK,MK_LBUTTON,MAKELPARAM(hit.x+1,hit.y+2));SendMessageW(gResponseBody,EM_GETSEL,(WPARAM)&start,(LPARAM)&end);
    check(rendered.substr(start,end-start)==L"user_name","double click selects a complete English JSON field without quotes");
    const wstring expectedValue=LR"(hello-order-001 中文 \"引号\")";
    for(wchar_t target : wstring(L"h-0 中\\\"")){
        size_t position=hello+expectedValue.find(target);
        SendMessageW(gResponseBody,EM_SETSEL,position,position);
        SendMessageW(gResponseBody,EM_POSFROMCHAR,(WPARAM)&hit,(LPARAM)position);
        SendMessageW(gResponseBody,WM_LBUTTONDBLCLK,MK_LBUTTON,MAKELPARAM(hit.x+1,hit.y+2));
        responseSelection(start,end);
        check(start==hello&&end==hello+expectedValue.size(),"double click inside a formatted string selects exactly its value");
        wchar_t selected[128]{};
        SendMessageW(gResponseBody,EM_GETSELTEXT,0,(LPARAM)selected);
        check(selected==expectedValue,"selected Rich Edit text includes punctuation, spaces, Chinese and escaped quotes");
    }
    tab->rawView=true;showResponsePage();check(responseText()==toWide(tab->responseBody.raw()),"raw view preserves the original JSON text");
    SendMessageW(gResponseBody,EM_POSFROMCHAR,(WPARAM)&hit,(LPARAM)(responseText().find(L"hello")+2));
    SendMessageW(gResponseBody,WM_LBUTTONDBLCLK,MK_LBUTTON,MAKELPARAM(hit.x+1,hit.y+2));responseSelection(start,end);
    check(responseText().substr(start,end-start)==L"hello","raw view keeps word selection");
    SendMessageW(gResponseBody,EM_SETSEL,0,-1);CHARFORMAT2W rawFormat{};rawFormat.cbSize=sizeof(rawFormat);SendMessageW(gResponseBody,EM_GETCHARFORMAT,SCF_SELECTION,(LPARAM)&rawFormat);
    check((rawFormat.dwMask&CFM_COLOR)&&rawFormat.crTextColor==COLOR_PRIMARY&&!(rawFormat.dwEffects&CFE_BOLD),"raw view clears syntax formatting");
    tab->rawView=false;showResponsePage();
    setText(gUrl,L"not-a-url");const auto oldBody=tab->responseBody.raw();sendCurrent();
    check(!tab->sending&&tab->responseBody.raw()==oldBody&&!tab->validation.empty(),"invalid URL is rejected without removing the last response");
    setText(gUrl,L"http://127.0.0.1/test");selectEditorPage(2);selectBodyType(1);setText(gBody,L"{");sendCurrent();
    check(!tab->sending&&tab->responseBody.raw()==oldBody&&gEditorPage==2,"invalid JSON is rejected before transport and preserves response");
    setText(gBody,L"{\r\n\"中文😀\": ?}");sendCurrent();
    wchar_t selectedError[8]{};
    SendMessageW(gBody,EM_GETSELTEXT,0,(LPARAM)selectedError);
    check(wstring(selectedError)==L"?"&&tab->validation.find(L"第 2 行，第 8 个字符")!=wstring::npos,
          "JSON validation selects the offending character after CRLF, CJK and a surrogate pair");
    SendMessageW(gBody,EM_REPLACESEL,TRUE,(LPARAM)L"1");
    check(tab->jsonRecheckPending&&!textOf(gValidation).empty(),"editing a reported JSON error schedules idle validation");
    const auto deadline=GetTickCount64()+1500;
    while(tab->jsonRecheckPending&&GetTickCount64()<deadline){
        MSG timer{};
        if(PeekMessageW(&timer,gWindow,WM_TIMER,WM_TIMER,PM_REMOVE))DispatchMessageW(&timer);
        else Sleep(5);
    }
    check(tab->validation.empty()&&textOf(gValidation).empty()&&!(GetWindowLongW(gValidation,GWL_STYLE)&WS_VISIBLE),
          "idle JSON validation clears the corrected diagnostic and hides its row");
    setText(gBody,L"{");formatCurrentJson(false);
    SendMessageW(gBody,EM_SETSEL,0,-1);SendMessageW(gBody,EM_REPLACESEL,TRUE,(LPARAM)L"[1]");
    openRequest(second);const auto otherValidation=selectedTab()->validation;
    SendMessageW(gWindow,WM_TIMER,JSON_RECHECK_TIMER,0);
    check(tab->validation.empty()&&textOf(gValidation)==otherValidation,"background JSON correction stays with its tab");
    openRequest(request,c);
    auto original=snapshotCurrent();
    tab->responseRequest=std::make_unique<RequestSnapshot>(original);
    auto changed=original;changed.body="{}";
    check(matchesResponse(*tab,original)&&!matchesResponse(*tab,changed),"case response belongs to the sent request body");
    gImporting=true;gImportFolderId="folder";gImportCancel=false;
    SendMessageW(gWindow,WM_COMMAND,IDM_CANCEL_IMPORT,0);
    auto cancelledImport=new ImportDownload();cancelledImport->targetId="folder";
    SendMessageW(gWindow,WM_IMPORT_DONE,(WPARAM)cancelledImport,0);
    check(gImportCancel&&!gImporting&&gImportFolderId.empty(),"cancelled import drops even a completed download and clears folder status");
    setText(gBody,L"{}");finish(tab,false,true);
    check(tab->summary.find(L"已取消")==0&&tab->responseBody.raw()==oldBody&&tab->oldResponse,"cancelled requests retain explicitly labelled previous response");
    finish(tab,false);check(tab->summary.find(L"网络错误")==0&&tab->responseBody.raw()==oldBody,"network failures preserve previous response");
    finish(tab,true,false,500);check(tab->responseBody.raw()=="{\"new\":true}"&&tab->statusCode==500&&!tab->oldResponse&&responseToolbarText(textOf(gSummary))==L"500 Test · 耗时 42 ms","HTTP 500 replaces response normally and the toolbar shows status and duration");
    runLargeResponseFindTests(tab);runResponseFindTests(tab,request,c,second);
    tab->rawView=true;captureView();showResponsePage();
    openRequest(second);finish(tab,true,false,201);check(textOf(gUrl)==toWide(second->url),"background completion does not replace the selected request editor");
    openRequest(request,c);check(tab->rawView&&textOf(gResponseFindEdit)==L"match"&&!gResponseFindVisible,"response mode and search query belong to each tab");
    check(saveNow(),"case response can be saved");

    testRequestSpinner();
    tab->sending=true;tab->cancel=false;tab->started=std::chrono::steady_clock::now()-std::chrono::milliseconds(200);
    tab->summary=L"请求中";updateResponseSummary();
    SendMessageW(gWindow,WM_TIMER,REQUEST_TIMER,0);check(textOf(gSummary).find(L"请求中")==0&&textOf(gSummary).find(L" ms")==wstring::npos,"pending request shows activity without elapsed time");
    cancelCurrent();check(tab->cancel&&tab->summary.find(L"正在取消")==0&&textOf(gSummary).find(L" ms")==wstring::npos,"cancel button immediately enters cancelling state without displaying elapsed time");finish(tab,false,true);
    check(saveNow(),"request activity does not invalidate saving response content");

    setText(gUrl,L"http://127.0.0.1/unsaved");size_t count=gTabs.size();closeChoice=IDCANCEL;closeTab(gSelectedTab);
    check(gTabs.size()==count&&tabDirty(*tab),"cancel close keeps all tabs and edits");
    closeChoice=IDYES;failSave=true;closeTab(gSelectedTab);check(gTabs.size()==count&&tabDirty(*tab),"save failure prevents closing");failSave=false;
    closeChoice=IDNO;closeTab(gSelectedTab);openRequest(request,c);check(!tabDirty(*selectedTab())&&c->url!="http://127.0.0.1/unsaved","discard restores the saved case and reopens cleanly");
    setText(gUrl,L"http://127.0.0.1/dirty-case");openRequest(second);selectEditorPage(2);setText(gBody,L"{\"changed\":true}");saveEditor();
    int prompts=closePrompts;count=gTabs.size();closeChoice=IDCANCEL;closeTabRange(gSelectedTab,IDM_TAB_CLOSE_ALL);
    check(closePrompts==prompts+1&&gTabs.size()==count,"batch close asks once and cancels atomically");
    closeChoice=IDNO;closeTabRange(gSelectedTab,IDM_TAB_CLOSE_ALL);check(gTabs.empty()&&!workspaceDirty(),"batch discard restores all target drafts");
    testCaseParameterNotes(request);
    testBackgroundResponse(request, second, c);
    testScopedSaving(request, second, c);
    testAsyncDiagnostics(second,request);
    testQueuedSaving(request,second,c);
    testConflictExport(request,second,c);
    testCachedConflictExport(request,second,c);
    RECT saveBounds=boundsInWindow(gSave),emptyClient{};GetClientRect(gWindow,&emptyClient);
    check(IsWindowEnabled(gSave)&&(GetWindowLongPtrW(gSave,GWL_STYLE)&WS_VISIBLE)&&(GetWindowLongPtrW(gSave,GWL_STYLE)&WS_TABSTOP)&&
          saveBounds.left>=0&&saveBounds.top>=0&&saveBounds.right<=emptyClient.right&&saveBounds.bottom<=emptyClient.bottom&&
          saveBounds.right>saveBounds.left&&saveBounds.bottom>saveBounds.top,"workspace save remains visible and keyboard-accessible when all request tabs are closed");
    RECT createBounds=boundsInWindow(gEmptyNewRequest),treeBounds=boundsInWindow(gTree);
    check((GetWindowLongPtrW(gEmptyNewRequest,GWL_STYLE)&WS_VISIBLE)&&IsWindowEnabled(gEmptyNewRequest)&&textOf(gEmptyNewRequest)==L"新建接口"&&
          createBounds.left>=treeBounds.right&&createBounds.right<=emptyClient.right&&
          createBounds.top>=0&&createBounds.bottom<=emptyClient.bottom,
          "empty workspace offers a visible new-request action inside the main panel");

    createRequest(gData.folders[0].get(),L"未保存接口");
    check(!(GetWindowLongPtrW(gEmptyNewRequest,GWL_STYLE)&WS_VISIBLE),"new-request empty action hides while an editor is open");
    closeChoice=IDNO;closeTab(gSelectedTab);check(gData.folders[0]->requests.size()==2&&gTabs.empty(),"discarding an unsaved new request removes it");
    auto savedFolders=std::move(gData.folders);
    gSelectedFolder=nullptr;
    rebuildTree();
    auto only=createFolder(nullptr,L"Only");
    createRequest(only,L"Only request");
    TreeRedrawProbe lastRoot;
    SetWindowSubclass(gTree,observeTreeRedraw,72,(DWORD_PTR)&lastRoot);
    deleteConfirmedFolder(only);
    check(!lastRoot.resets && lastRoot.inserts==1 && lastRoot.deletes==1 && gTabs.empty() &&
          gData.folders.size()==1 && gSelectedFolder==gData.folders.front().get() && gSelectedFolder->name=="默认目录" &&
          TreeView_GetSelection(gTree)==TreeView_GetRoot(gTree) && TreeView_GetCount(gTree)==1,
          "deleting the last root inserts the default folder in the same incremental update");
    RemoveWindowSubclass(gTree,observeTreeRedraw,72);
    gData.folders.swap(savedFolders);
    gSelectedFolder=gData.folders.front().get();
    rebuildTree();
    openRequest(request);setText(gUrl,L"http://127.0.0.1/exit");closeChoice=IDCANCEL;SendMessageW(gWindow,WM_CLOSE,0,0);
    check(IsWindow(gWindow)&&workspaceDirty(),"cancel exit preserves the session");
    closeChoice=IDYES;failSave=true;SendMessageW(gWindow,WM_CLOSE,0,0);check(IsWindow(gWindow)&&workspaceDirty(),"failed exit save keeps the window open");failSave=false;
    bool completed=false;
    gServices.saveChanges=[&](const AppData&,const SaveDelta&){
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        completed=true;return WorkspaceSave::BackupFailed;
    };
    SendMessageW(gSave,BM_CLICK,0,0);
    closeChoice=IDCANCEL;SendMessageW(gWindow,WM_CLOSE,0,0);
    check(completed && !gPendingSave && IsWindow(gWindow) && gSaveFailed && workspaceDirty() &&
          textOf(gValidation).find(L"无法备份")!=wstring::npos,
          "exit waits for background backup failure and keeps the unsaved draft on cancel");
    gServices.saveChanges={};
    closeChoice=IDNO;SendMessageW(gWindow,WM_CLOSE,0,0);check(!IsWindow(gWindow),"explicit discard exits");
}
static LRESULT CALLBACK observeSaveEnable(HWND h,UINT message,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR) {
    // The native button can draw synchronously during WM_ENABLE, before the next WM_PAINT.
    if(message==WM_ENABLE && w)
        check((GetWindowLongPtrW(gSaveMore,GWL_STYLE)&WS_VISIBLE)!=0,
              "Save has its dropdown before the enabled button can paint");
    return DefSubclassProc(h,message,w,l);
}

static void testWorkspaceWindow(const string& mode, HWND window) {
    check(!workspaceReady()&&!IsWindowEnabled(gSave)&&!IsWindowEnabled(gAddFolder)&&
          !IsWindowEnabled(gEnvironment)&&!IsWindowEnabled(gEnvironmentMenu)&&
          textOf(gUrl).empty()&&!saveNow()&&saveCalls==0,
          "a failed startup protects the workspace from edits and explicit saves");
    if(mode=="--locked"){
        SendMessageW(window,WM_CLOSE,0,0);
        AppData disk;
        check(!IsWindow(window)&&!saveCalls&&!closePrompts&&loadAppDataFromPath(testDataPath,disk)&&
              disk.folders.front()->requests.size()==2,"clean exit after an unreadable startup never writes the default catalog");
        return;
    }
    const bool recover=mode=="--recover";
    closeChoice=recover?IDYES:IDCANCEL;
    SendMessageW(gEmptyNewRequest,BM_CLICK,0,0);
    waitForReads();
    check(workspaceReady()&&IsWindowEnabled(gSave)&&IsWindowEnabled(gEnvironment)&&
          selectedTab()&&selectedTab()->request->id=="request"&&
          closePrompts==(recover?1:0),"retry or confirmed recovery reloads requests and re-enables normal editing");
    if(!workspaceReady()||!selectedTab())return;
    WorkspaceStore other(testDataPath);
    AppData updated;
    check(other.load(updated)==WorkspaceLoad::Loaded,"second instance loads the shared fixture");
    if(updated.folders.empty())return;
    updated.folders.front()->name="Changed elsewhere";
    check(other.save(updated)==WorkspaceSave::Saved,"second instance saves the newer version");
    if(recover){
        closeChoice=IDCANCEL;
        setText(gUrl,L"https://example.test/edited");
        check(!saveNow()&&gSaveFailed&&workspaceDirty()&&textOf(gUrl)==L"https://example.test/edited"&&
              textOf(gValidation).find(L"其他位置")!=wstring::npos&&closePrompts==2,
              "conflicting explicit save reports the conflict and preserves the draft");
        closeChoice=IDNO;
    }else gData.sidebarWidth=278;
    SendMessageW(window,WM_CLOSE,0,0);
    AppData disk;
    check(!IsWindow(window)&&saveCalls==(recover?1:0)&&loadAppDataFromPath(testDataPath,disk)&&
          disk.folders.front()->name=="Changed elsewhere","exit keeps external changes even after local layout changes");
}

int main(int argc,char** argv) {
    std::cout.setf(std::ios::unitbuf);SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX);
    gServices={loadTestData,saveTestData,
        [](EnvironmentSettings& env){return loadEnvironmentSettings(env,testDataPath);},
        [](const EnvironmentSettings&,const EnvironmentSettings& env){return saveEnvironmentSettings(env,testDataPath);},
        testTaskDialog,{},{},{}};
    testMode=argc>1;uiDpi::initialize();
    CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    wchar_t executable[MAX_PATH]{};GetModuleFileNameW(nullptr,executable,MAX_PATH);
    auto testRoot=std::filesystem::path(executable).parent_path()/L"ui-sandbox";
    if(testMode)testRoot/=toWide(newId());testDataPath=(testRoot/L"data.json").wstring();
    if(!testMode){CoUninitialize();return runMainWindow(GetModuleHandleW(nullptr),SW_SHOWNORMAL,gServices);}
    const string mode=argv[1];
    WorkspaceStore workspace(testDataPath);
    HANDLE locked=INVALID_HANDLE_VALUE;
    int startupBodyWrites = 0;
    std::promise<void> releaseStartup;
    auto startupGate=releaseStartup.get_future().share();
    std::atomic<int> starts=0;
    std::atomic<DWORD> startupThread=0;
    if(mode=="--test" || mode=="--loading"){
        gServices.loadData = [&](AppData& data) {
            ++starts;
            startupThread=GetCurrentThreadId();
            startupGate.wait_for(std::chrono::seconds(3));
            return loadTestData(data);
        };
        gServices.saveLayout=[](const AppData&){++saveCalls;return true;};
    }else{
        AppData fixture;loadTestData(fixture);
        if(mode=="--recover"){
            check(saveAppDataToPath(fixture,testDataPath+L".bak.1"),"recovery fixture has a usable backup");
            std::ofstream(std::filesystem::path(testDataPath),std::ios::binary)<<"{damaged";
        }else{
            check(saveAppDataToPath(fixture,testDataPath),"startup fixture is saved");
            locked=CreateFileW(testDataPath.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,0,nullptr);
            check(locked!=INVALID_HANDLE_VALUE,"startup fixture is locked");
        }
        gServices.loadData=[&](AppData& data){return workspace.load(data);};
        gServices.saveData=[&](const AppData& data){++saveCalls;return workspace.save(data);};
        gServices.saveLayout=[&](const AppData& data){return workspace.saveLayout(data);};
        gServices.restoreBackup=[&]{return workspace.restoreBackup();};
        gServices.exportConflictCopy=[&](const AppData& data,ConflictCopyMode copyMode){
            return workspace.exportConflictCopy(data,copyMode);
        };
    }
    gInstance=GetModuleHandleW(nullptr);gDpi=uiDpi::system();
    WNDCLASSW find{};find.hInstance=gInstance;find.lpfnWndProc=responseFindPanelProc;find.lpszClassName=L"FeatherApiResponseFind";find.hbrBackground=(HBRUSH)(COLOR_WINDOW+1);RegisterClassW(&find);
    WNDCLASSW wc{};wc.hInstance=gInstance;wc.lpfnWndProc=windowProc;wc.lpszClassName=L"FeatherApiControllerTests";RegisterClassW(&wc);
    HWND window=CreateWindowW(wc.lpszClassName,L"FeatherApi tests",WS_OVERLAPPEDWINDOW,0,0,1280,820,nullptr,nullptr,gInstance,nullptr);
    check(window!=nullptr,"test window creates with isolated data");
    if(window)SetWindowSubclass(gSave,observeSaveEnable,74,0);
    if(window && (mode=="--test" || mode=="--loading")){
        SetWindowSubclass(gBody, observeEditorWrites, 72, (DWORD_PTR)&startupBodyWrites);
        SendMessageW(window,WM_COMMAND,MAKEWPARAM(IDC_EMPTY_NEW_REQUEST,BN_CLICKED),0);
        SendMessageW(window,WM_COMMAND,IDM_SAVE_ALL,0);
        check(gWorkspaceRead.running() && !gWorkspaceRead.ready() && !workspaceReady() &&
              !IsWindowEnabled(gEmptyNewRequest) && !IsWindowEnabled(gTree) && !IsWindowEnabled(gSave) &&
              !IsWindowEnabled(gEnvironment) && gData.folders.empty() && !saveNow() && !saveCalls,
              "startup returns before disk I/O finishes and blocks editing, repeated loads and saves");
        releaseStartup.set_value();
        if(mode=="--loading"){
            SendMessageW(window,WM_CLOSE,0,0);
            check(!IsWindow(window) && !gWorkspaceRead.running() && !workspaceReady() &&
                  gData.folders.empty() && !saveCalls && !closePrompts && starts==1,
                  "closing during startup joins the reader without publishing data or writing layout");
            window=nullptr;
        }
    }
    if(window)waitForReads();
    if(locked!=INVALID_HANDLE_VALUE)CloseHandle(locked);
    if(window && mode=="--test"){
        RemoveWindowSubclass(gBody, observeEditorWrites, 72);
        check(starts==1 && startupThread!=GetCurrentThreadId() && workspaceReady() &&
              IsWindowEnabled(gEmptyNewRequest) && !startupBodyWrites,
              "a single background load publishes the startup tab on Params without loading the body");
    }
    if(window){if(mode=="--test")runControllerTests();else testWorkspaceWindow(mode,window);}
    if(gRichEditModule){FreeLibrary(gRichEditModule);gRichEditModule=nullptr;}
    CoUninitialize();std::cout<<failures<<" failure(s)\n";return failures?1:0;
}
