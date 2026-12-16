"""Run the production EXE on an interactive Windows desktop using only loopback HTTP."""

import argparse
import ctypes
from ctypes import wintypes
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import threading

import real_e2e as gui
from core_e2e import select_tree


class Handler(BaseHTTPRequestHandler):
    document = json.dumps({"openapi": "3.0.1", "paths": {
        f"/item/{i}": {"get": {}} for i in range(5000)
    }}).encode()

    def do_GET(self):
        responses = {"/ok": b'{"message":"featherapi-ok"}', "/openapi.json": self.document}
        payload = responses.get(self.path, b'{"message":"featherapi-error"}')
        self.send_response(200 if self.path in responses else 404)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


def dialog(window, name):
    handles = []
    callback = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    @callback
    def inspect(hwnd, _):
        pid = wintypes.DWORD()
        window.user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value == window.pid and window.user32.IsWindowVisible(hwnd):
            cls = ctypes.create_unicode_buffer(128)
            window.user32.GetClassNameW(hwnd, cls, len(cls))
            if cls.value == name:
                handles.append(hwnd)
        return True

    window.user32.EnumWindows(inspect, 0)
    return handles[0] if handles else None


def check_independent_save(exe):
    with gui.isolated_workspace() as folder:
        path = folder / "data.json"
        gui.seed_data(path)
        legacy = json.loads(path.read_bytes())
        requests = legacy["Folders"][0]["Requests"]
        second_url = "https://example.invalid/second"
        case_url = "https://example.invalid/case"
        raw, pretty = '{"测试":42}', '{\r\n  "测试": 42\r\n}'
        requests.append(dict(requests[0], Id="request-2", Name="第二个接口", Url=second_url))
        requests[0]["Cases"] = [dict(
            Id="case-1", Name="旧用例", Method="GET", Url=case_url, ResponseSummary="200 OK    7 ms",
            ResponseRawBody=raw, ResponsePrettyBody=pretty)]
        path.write_text(json.dumps(legacy, ensure_ascii=False), encoding="utf-8")
        original = path.read_bytes()

        def check_disk(first, second, case):
            saved = gui.read_data(path)["Folders"][0]["Requests"]
            gui.require([r["Url"] for r in saved] == [first, second], "SQLite 中的接口与保存范围不一致")
            item = saved[0]["Cases"][0]
            gui.require(item["Url"] == case and item["ResponseRawBody"] == raw and
                        item["ResponsePrettyBody"] == pretty, "用例 URL 或两种响应正文未正确保留")

        first_edit, second_edit, case_edit = (value + "/edited" for value in (gui.SEED_URL, second_url, case_url))
        process, window = gui.launch(exe, path, 15)
        try:
            gui.require_isolated_workspace(window, path)
            check_disk(gui.SEED_URL, second_url, case_url)
            window.set_text(gui.IDC_URL, first_edit)
            select_tree(window, (0, 1))
            gui.require(window.text(gui.IDC_URL) == second_url, "无法打开第二个接口")
            window.set_text(gui.IDC_URL, second_edit)
            window.click(gui.IDC_SAVE)
            check_disk(gui.SEED_URL, second_edit, case_url)
            select_tree(window, (0, 0, 0))
            gui.require(window.text(gui.IDC_URL) == case_url, "无法打开旧用例")
            window.set_text(gui.IDC_URL, case_edit)
            window.click(gui.IDC_SAVE)
            check_disk(gui.SEED_URL, second_edit, case_edit)
            select_tree(window, (0, 0))
            gui.require(window.text(gui.IDC_URL) == first_edit, "保存其他标签时丢失了首个接口的草稿")
            window.click(gui.IDC_SAVE)
            check_disk(first_edit, second_edit, case_edit)
            gui.stop(process, window, 10)
        finally:
            gui.force_stop(process)
        process, window = gui.launch(exe, path, 15)
        try:
            gui.require_isolated_workspace(window, path)
            check_disk(first_edit, second_edit, case_edit)
            gui.stop(process, window, 10)
            gui.require(path.read_bytes() == original, "修改 SQLite 时意外覆盖旧 JSON")
            gui.report("PASS 两个接口和独立用例可分别保存，其他草稿及响应保留，重开后旧 JSON 未变")
        finally:
            gui.force_stop(process)


def check_import(exe, origin):
    # Match IDC_TREE, IDM_FOLDER_IMPORT and IDC_PROMPT_EDIT in main_window.cpp.
    tree_id, import_id, url_id = 102, 1002, 900
    wm_command, id_ok = 0x0111, 1
    tvm_getnextitem, tvm_selectitem, tvgn_root, tvgn_caret = 0x110A, 0x110B, 0, 9
    with gui.isolated_workspace() as folder:
        path = folder / "data.json"
        gui.seed_data(path)
        process, window = gui.launch(exe, path, 15)
        try:
            gui.require_isolated_workspace(window, path)
            draft = gui.SEED_URL + "/draft"
            window.set_text(gui.IDC_URL, draft)
            tree = window.control(tree_id)
            root = window.send(tree, tvm_getnextitem, tvgn_root)
            gui.require(root and window.send(tree, tvm_selectitem, tvgn_caret, root), "无法选中导入目录")
            window.user32.PostMessageW(window.hwnd, wm_command, import_id, 0)
            prompt = gui.until("导入地址窗口", 5, lambda: dialog(window, "FeatherApiPrompt"), process)
            address = ctypes.create_unicode_buffer(origin + "/openapi.json")
            field = window.user32.GetDlgItem(prompt, url_id)
            gui.require(field and window.send(field, gui.WM_SETTEXT, 0, ctypes.addressof(address)),
                        "无法填写本机文档地址")
            window.user32.PostMessageW(prompt, wm_command, id_ok, 0)
            notice = gui.until("导入结果", 20, lambda: dialog(window, "#32770"), process)
            data = gui.read_data(path)
            requests = data["Folders"][0]["Requests"]
            expected = [origin + f"/item/{i}" for i in range(5000)]
            gui.require(requests[0]["Id"] == gui.REQUEST_ID and requests[0]["Url"] == gui.SEED_URL and
                        [r["Url"] for r in requests[1:]] == expected,
                        "批量导入后的原始请求、接口数量、URL 或顺序有误")
            gui.require(window.user32.PostMessageW(notice, gui.WM_CLOSE, 0, 0), "无法关闭导入结果")
            gui.until("导入结果关闭", 5, lambda: not window.user32.IsWindow(notice), process)
            gui.require(window.text(gui.IDC_URL) == draft, "导入时丢失了无关接口的草稿")
            window.set_text(gui.IDC_URL, gui.SEED_URL)
            gui.stop(process, window, 10)
            gui.report("PASS 生产 EXE 从本机下载并导入 5000 个接口，已核对磁盘上的 URL、顺序和原有请求")
        finally:
            gui.force_stop(process)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=Path(__file__).resolve().parents[1] / "build/release/FeatherApi.exe")
    exe = parser.parse_args().exe.resolve()
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        origin = f"http://127.0.0.1:{server.server_port}"
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            gui.run(argparse.Namespace(
                exe=exe, url=origin + "/ok", expected_status=200, expected_body_fragment="featherapi-ok",
                error_url=origin + "/missing", error_status=404, error_body_fragment="featherapi-error",
                startup_timeout=15, request_timeout=15, shutdown_timeout=10))
            check_independent_save(exe)
            check_import(exe, origin)
        finally:
            server.shutdown()


if __name__ == "__main__":
    main()
