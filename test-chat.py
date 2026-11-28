"""Exercise chat panes, live tools, streaming, and exact save/reopen through Edit's terminal."""
import json
import os
import pty
import re
import select
import signal
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

binary = Path("edit").resolve()
live = "--live" in sys.argv
sent = []
release = threading.Event()
hold = threading.Event()
annotation_resume = threading.Event()
annotation_resume.set()


# Emit an SSE response for one round of a synthetic agent session.
#
# Arguments:
#   self (Fixture): the current HTTP connection
#
# Returns:
#   (None): writes response records to the editor
#
class Fixture(BaseHTTPRequestHandler):
    def do_POST(self) -> None:
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        sent.append(body)
        assert self.path == "/v1/chat/completions" and body["stream"]
        paused = body["messages"][-1]["content"] == "interrupt me"
        if paused and sum(r["messages"][-1]["content"] == "interrupt me" for r in sent) == 1:
            self.send_response(503)
            self.send_header("Retry-After", "1")
            self.end_headers()
            self.wfile.write(b'{"guidance":{"retryable":true}}')
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        events = []
        reason = "stop"
        source = str(root / "example.c")
        if body["messages"][-1]["content"] == "stream error fixture":
            call = {"index": 0, "id": "unfinished", "function": {"name": "create_buffer",
                    "arguments": json.dumps({"name": "unfinished.c", "text": "partial"})}}
            for event in ({"choices": [{"delta": {"tool_calls": [call]}, "finish_reason": "tool_calls"}]},
                          {"error": {"code": "failed", "message": "Model emitted an invalid tool call"}}):
                self.wfile.write(b"data: " + json.dumps(event).encode() + b"\n\n")
            self.wfile.write(b"data: [DONE]\n\n")
            return
        if paused:
            delta = {"reasoning_content": "Still thinking.", "tool_calls": [
                {"index": 0, "id": "pending", "type": "function",
                 "function": {"name": "create_buffer", "arguments": '{"name":"never.c","text":"never"}'}}]}
            self.wfile.write(b"data: " + json.dumps({"choices": [{"delta": delta}]}).encode() + b"\n\n")
            hold.wait(15)
            return
        if body["messages"][-1]["role"] == "user" and body["messages"][-1]["content"].startswith("Annotate "):
            prompt = body["messages"][-1]["content"]
            if "Helper.swift" in prompt:
                assert [t["function"]["name"] for t in body["tools"]] == ["propose_annotations"]
                assert prompt.endswith(failure) and "func access" not in prompt
                good = {"before_line": 1, "comment": "Exposes the supplied message as the localized description."}
                assert "selected bytes [1233, 1393)" in prompt
                annotation_resume.wait(15)
                calls = [("edit_buffer", {"name": "Helper.swift", "old_text": "switch", "new_text": "changed"}),
                         ("propose_annotations", {"annotations": [good, {"before_line": 8, "comment": "Wrong scope."}]}),
                         ("propose_annotations", {"annotations": [good]})]
            else:
                function = original[:original.index("}\n") + 1]
                selected = "Exact selection follows:" in prompt
                args = {"annotations": [{"before_line": 1 if selected else 2,
                                         "comment": "WARNING: A zero divisor causes undefined behavior."}]}
                if not selected:
                    args["function_text"] = function
                    args["annotations"].insert(0, {"before_line": 2, "comment": "Integer division truncates toward zero."})
                    args["annotations"].insert(0, {"before_line": 1, "comment": "Compute the integer ratio."})
                calls = [("propose_annotations", args)]
            for index, (name, args) in enumerate(calls):
                events.append({"tool_calls": [{"index": index, "id": f"annotation_{index}", "type": "function",
                                               "function": {"name": name, "arguments": json.dumps(args)}}]})
            reason = "tool_calls"
        elif len(sent) == 1:
            events.append({"reasoning_content": "Reading the open document."})
            calls = [("list_buffers", {}), ("read_buffer", {"name": source}),
                     ("edit_buffer", {"name": source, "old_text": "old", "new_text": "new"}),
                     ("create_buffer", {"name": "created.c", "text": "created\n"}), ("edit_help", {})]
            for index, (name, args) in enumerate(calls):
                raw = json.dumps(args)
                events.append({"tool_calls": [{"index": index, "id": f"call_{index}",
                                              "type": "function", "function": {"name": name, "arguments": raw[:1]}}]})
                events.append({"tool_calls": [{"index": index, "function": {"arguments": raw[1:]}}]})
            reason = "tool_calls"
        else:
            events.extend([{"reasoning_content": "Looking back."}, {"content": "Round finished."}])
        for delta in events:
            frame = {"model": "fixture", "choices": [{"delta": delta, "finish_reason": None}], "error": None}
            self.wfile.write(b"data: " + json.dumps(frame).encode() + b"\n\n")
            if len(sent) == 1 and "reasoning_content" in delta:
                release.wait(8)
        self.wfile.write(b'data: {"choices":[{"delta":{},"finish_reason":"' + reason.encode() + b'"}]}\n\ndata: [DONE]\n\n')


# Drain terminal redraws until a visible marker arrives.
#
# Arguments:
#   marker (bytes): bytes expected in the terminal output
#   timeout (int): maximum wait in seconds
#
# Returns:
#   (bytes): the matching sequence of frames
#
def wait(marker: bytes, timeout: int = 10) -> bytes:
    data = bytearray()
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if select.select([fd], [], [], 0.2)[0]:
            chunk = os.read(fd, 65536)
            if not chunk:
                break
            data.extend(chunk)
            if marker in data:
                return bytes(data)
    raise AssertionError((marker, bytes(data[-2500:])))


# Launch the ordinary editor against one file with isolated session settings.
#
# Arguments:
#   path (Path): document or saved conversation
#
# Returns:
#   (tuple): editor process and its terminal master
#
def launch(path: Path | None) -> tuple:
    master, slave = pty.openpty()
    import termios
    termios.tcsetwinsize(slave, (35, 160))
    editor = subprocess.Popen([binary] + ([path] if path else []), cwd=root, env=env, stdin=slave, stdout=slave, stderr=slave)
    os.close(slave)
    return editor, master


with tempfile.TemporaryDirectory() as directory:
    root = Path(directory).resolve()
    env = dict(os.environ, HOME=directory, EDIT_SESSION=str(root / "snapshot"), EDIT_RECENT=str(root / "recent"), EDIT_ASPELL="/nonexistent")
    system = "Use the editor tools. Report the literal requested result."
    (root / ".agents.md").write_text(system)
    doc = root / "example.c"
    doc.write_text("old\n")
    if live and "EDIT_COMPLETION_URL" not in env:
        config = Path.home() / ".edit/completion-url"
        (root / ".edit").mkdir(exist_ok=True)
        (root / ".edit/completion-url").write_bytes(config.read_bytes())
    if not live:
        server = ThreadingHTTPServer(("127.0.0.1", 0), Fixture)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        env["EDIT_COMPLETION_URL"] = f"http://127.0.0.1:{server.server_port}/v1/chat/completions"
    proc, fd = launch(doc)
    try:
        wait(b"C-h help")
        os.write(fd, b"\x06\x1bxchat-open\r")
        frame = wait(b"Enter sends")
        assert b"example.c" in frame and b"System" in frame and b"chat-" in frame
        prompt = b"Use list_buffers then read_buffer on example.c. Reply with the buffer contents."
        if live:
            prompt = (b"Use editor tools to read example.c, replace old with new, create created.c with text hello, "
                      b"and consult edit_help for the save shortcut. Reply when done.")
        if not live:
            os.write(fd, b"First line.\x03\x03\x1b[13;2u")
        os.write(fd, prompt + b"\r")
        if not live:
            wait(b"Reading the open document.")
            # Leave a streaming chat, open the selector in the right pane, and return to the same stream.
            os.write(fd, b"\x18b")
            wait(b"opened example.c")
            os.write(fd, b"\x18\x02")
            frame = wait(b"buffers: k mark")
            assert b"\x1b[34;1H\x1b[7mexample.c" in frame and b"\x1b[34;81H\x1b[7m*buffers*" in frame
            os.write(fd, b"\x0e\r")
            wait(b"opened chat-1.editchat")
            os.write(fd, b"\x03p")
            release.set()
            os.write(fd, b"\x1b>")
            wait(b"Round finished.")
        else:
            frame = wait(b"Tool result", 210)
            if b"chat finished" not in frame:
                wait(b"chat finished", 210)
        os.write(fd, b"\x18\x13")
        wait(b"saved")
        archive, = root.glob("*.editchat")
        raw = archive.read_bytes()
        assert raw.startswith(b"Edit chat 1\n")
        saved = json.loads(raw.split(b"\n", 1)[1])
        if live:
            print([(m["role"], m.get("content", "")[:100]) for m in saved["messages"] if m["role"] != "system"])
            names = {call["function"]["name"] for msg in saved["messages"] for call in msg.get("tool_calls", [])}
            assert {"read_buffer", "edit_buffer", "create_buffer", "edit_help"} <= names, names
            assert any(m.get("reasoning_content") for m in saved["messages"])
            os.write(fd, b"\x18o\x18\x13")
            wait(b"saved")
            assert doc.read_text().strip() == "new", doc.read_text()
            os.write(fd, b"\x18b\r")
            wait(b"opened created.c")
            os.write(fd, b"\x18\x13")
            wait(b"saved")
            assert (root / "created.c").read_text().strip() == "hello", (root / "created.c").read_bytes()
        else:
            history = sent[1]["messages"]
            assert history[0]["content"] == system and history[1]["content"] == "First line.\n" + prompt.decode()
            assert history[2]["reasoning_content"] == "Reading the open document."
            assert len(sent[0]["tools"]) == len(history[2]["tool_calls"]) == 5
            assert "cursor 1" in history[3]["content"] and history[4]["content"] == "old\n", history
            assert history[5]["content"] == "Applied in Edit." and history[6]["content"] == "Created in Edit.", history
            assert "chat-clear" in history[7]["content"]
            # Save the edited source through the left pane; chat focus was preserved.
            os.write(fd, b"\x18o\x18\x13")
            wait(b"saved")
            assert doc.read_text() == "new\n"
            os.write(fd, b"\x18odrafted follow up\x1bxchat-save-as\r")
            wait(b"save chat as:")
            archive = root / "my-conversation"
            os.write(fd, str(archive).encode() + b"\r")
            wait(b"saved")
            assert json.loads(archive.read_bytes().split(b"\n",1)[1])["draft"] == "drafted follow up"
            proc.kill()
            proc.wait()
            os.close(fd)
            (root / ".agents.md").write_text("different prompt")
            proc, fd = launch(archive)
            wait(b"C-h help")
            os.write(fd, b"!\r")
            wait(b"chat running")
            deadline = time.monotonic() + 10
            while len(sent) < 3 and time.monotonic() < deadline:
                select.select([], [], [], 0.02)
            assert sent[2]["messages"][:-1] == saved["messages"]
            assert sent[2]["messages"][-1]["content"] == "drafted follow up!"
            assert sent[2]["model"] == "fixture"
            assert sent[2]["tools"] == saved["tools"] and sent[2]["reasoning_effort"] == saved["reasoning_effort"]
            wait(b"Round finished.")
            os.write(fd, b"\x1bxchat-clear\r")
            wait(b"chat context cleared")
            os.write(fd, b"\x18\x13")
            wait(b"saved")
            cleared = json.loads(archive.read_bytes().split(b"\n",1)[1])
            assert cleared["messages"] == saved["messages"][:1]
            os.write(fd, b"\x1bxchat-new\r")
            wait(b"Enter sends")
            os.write(fd, b"\x18\x13")
            wait(b"saved")
            files = sorted(root.glob("*.editchat"))
            assert len(files) == 2
            os.write(fd, b"interrupt me\r")
            wait(b"retrying")
            wait(b"Still thinking.")
            os.write(fd, b"\x18\x13")
            wait(b"saved")
            partial = json.loads(files[-1].read_bytes().split(b"\n",1)[1])["messages"][-1]
            assert partial["partial"] and partial["tool_calls"][0]["id"] == "pending"
            os.write(fd, b"\x07")
            wait(b"chat canceled")
            hold.set()
            count = len(sent)
            # A window snapshot also preserves the conversation and draft.
            os.write(fd, b"unsent draft")
            wait(b"unsent draft")
            proc.send_signal(signal.SIGTERM)
            wait(b"\x1b[?1049l")
            assert proc.wait(timeout=5) == 0
            os.close(fd)
            proc, fd = launch(None)
            wait(b"unsent draft")
            os.write(fd, b"\x18\x13")
            wait(b"saved")
            restored = json.loads(files[-1].read_bytes().split(b"\n",1)[1])
            assert restored["draft"] == "unsent draft" and restored["messages"][-1]["partial"] == "Canceled."
            assert len(sent) == count and not (root / "never.c").exists()
            os.write(fd, b"\r")
            wait(b"chat finished")
            replay = sent[-1]["messages"]
            assert replay[-2]["reasoning_content"] == "Still thinking." and "never.c" in replay[-2]["content"]
            assert "tool_calls" not in replay[-2] and replay[-1]["content"] == "unsent draft"
            # Another window claims the new chat's archive before we save it.
            os.write(fd, b"\x1bxchat-new\r")
            wait(b"chat-3.editchat")
            occupied = root / "chat-3.editchat"
            occupied.write_text("another window's chat")
            os.write(fd, b"unsavable draft\x18b\r")
            wait(b"previous buffer still unsaved")
            os.write(fd, b"\x18bchat-3.editchat\r")
            assert b"unsavable draft" in wait(b"opened chat-3.editchat")
            os.write(fd, b"\x18k")
            assert b"unsavable draft" in wait(b"save failed")
            os.write(fd, b"\x18\x02")
            wait(b"buffers: k mark")
            os.write(fd, b"\x1b>\x10kx")
            assert b"chat-3.editchat" in wait(b"1 still marked (could not close)")
            os.write(fd, b"u\x07")
            wait(b"cancel")
            os.write(fd, b"\x18\x06new-file.c\r")
            wait(b"new file new-file.c (previous buffer still unsaved)")
            os.write(fd, b"\x18bchat-3.editchat\r")
            assert b"unsavable draft" in wait(b"opened chat-3.editchat")
            os.write(fd, b"\x03k")
            wait(b"killed")
            os.write(fd, b"\x18\x02")
            listed = wait(b"buffers: k mark")
            assert b"chat-3.editchat" not in listed, re.sub(rb"\x1b\[[0-9;?]*[A-Za-z]", b"", listed)[-6000:]
            assert occupied.read_text() == "another window's chat"
        # Exercise both scopes through M-x from a live source pane.
        source = root / "ratio.c"
        original = "int ratio(int x, int y) {\n    return x / y;\n}\nint untouched(void) { return 42; }\n"
        for selected in (False, True):
            proc.kill()
            proc.wait()
            os.close(fd)
            source.write_text(original)
            proc, fd = launch(source)
            wait(b"C-h help")
            if not selected and not live:
                (root / "neighbor.c").write_text("neighbor\n")
                os.write(fd, b"\x183\x18o\x18\x06neighbor.c\r")
                wait(b"opened neighbor.c")
                os.write(fd, b"\x18o")
                wait(b"other pane")
            if selected:
                # Cross 128 open files in the fixture and exercise the old eight-slot boundary live.
                background_files = 6 if live else 128
                for index in range(background_files):
                    name = f"keep-{index}.c"
                    (root / name).write_text(f"// open file {index}\n")
                    os.write(fd, b"\x18\x06" + name.encode() + b"\r")
                    wait(f"opened {name}".encode())
                os.write(fd, b"\x18\x06ratio.c\r")
                wait(b"opened ratio.c")
            os.write(fd, b"\x0e\x01" + (b"\x05\x00\x01" if selected else b"") + b"\x1bxchat-annotate\r")
            frame = wait(b"chat finished", 210 if live else 10)
            if not selected and not live:
                assert b"\x1b[34;1H\x1b[7mratio.c" in frame and b"\x1b[34;81H\x1b[7mchat-" in frame
                assert b"\x1b[7m*Suggested Changes*" not in frame
                # Interrupt the named prompt, select the hidden review in the same pane, then revisit chat.
                os.write(fd, b"\x18b\x18\x02")
                listed = wait(b"buffers: k mark")
                assert b"\x1b[34;81H\x1b[7m*buffers*" in listed, listed[-5000:]
                os.write(fd, b"\x1b>\x10\r")
                frame = wait(b"opened *Suggested Changes*")
                assert b"\x1b[34;1H\x1b[7mratio.c" in frame
                assert b"\x1b[34;81H\x1b[7m*Suggested Changes*" in frame and b"WARNING:" in frame
                os.write(fd, b"\x18bneighbor.c\r")
                wait(b"opened neighbor.c")
                os.write(fd, b"\x18bchat-\r")
                wait(b"opened chat-")
            if live:
                os.write(fd, b"\x18\x13")
                wait(b"saved")
                archive = max(root.glob("*.editchat"), key=lambda path: path.stat().st_mtime_ns)
                history = json.loads(archive.read_bytes().split(b"\n", 1)[1])["messages"]
                print([(m["role"], m.get("content"), m.get("tool_calls")) for m in history[2:]])
            else:
                messages = sent[-2]["messages"]
                assert [m["role"] for m in messages] == ["system", "user"]
                instruction = messages[1]["content"]
                start = original.index("    return")
                end = original.index(";", start) + 1
                scope = f"selected bytes [{start}, {end})" if selected else "innermost function containing the cursor"
                assert str(source) in instruction and f"Cursor: byte {start} (line 2, column 1)" in instruction
                assert scope in instruction and "WARNING:" in instruction
                assert ("read_buffer" in instruction) == (not selected)
            os.write(fd, b"\x18o\x18\x13")
            wait(b"saved")
            sidecar = Path(str(source) + ".edits")
            assert source.read_text() == original and "WARNING:" in sidecar.read_text()
            if selected:
                # Restore the source, review, chat and every background file.
                proc.send_signal(signal.SIGTERM)
                wait(b"\x1b[?1049l")
                assert proc.wait(timeout=5) == 0
                os.close(fd)
                proc, fd = launch(None)
                wait(b"session restored")
            if not live and not selected:
                assert b"changes 2\n" in sidecar.read_bytes()
                assert "Integer division truncates toward zero.\n    // WARNING:" in sidecar.read_text()
                os.write(fd, b"\x18u\x18\x13")
                wait(b"saved")
                assert b"changes 0\n" in sidecar.read_bytes()
                os.write(fd, b"\x18r")
                wait(b"redo")
            os.write(fd, b"\x03\x01\x18\x13")
            wait(b"saved")
            assert not sidecar.exists()
            annotated = source.read_text()
            assert "WARNING:" in annotated and annotated.endswith("int untouched(void) { return 42; }\n"), annotated
            # This fixture has no strings or pre-existing comments, so compare every code line directly.
            code = re.sub(r"/\*.*?\*/|//[^\n]*", "", annotated, flags=re.S)
            assert [line.rstrip() for line in code.splitlines() if line.strip()] == original.splitlines(), annotated
            warning = annotated.index("WARNING:")
            assert warning < annotated.index("return x / y;"), annotated
            if selected:
                assert annotated.startswith(original.splitlines(True)[0]), annotated
                for index in range(background_files):
                    os.write(fd, b"\x18b\r")
                    wait(f"opened keep-{index}.c".encode())
                if not live:
                    os.write(fd, b"\x18\x02")
                    wait(b"buffers: k mark")
                    os.write(fd, b"\x0e" + b"k" * background_files + b"x")
                    wait(f"killed {background_files} buffers".encode())
                    for index in range(background_files):
                        assert (root / f"keep-{index}.c").read_text() == f"// open file {index}\n"
        # Replay the Swift selection and attempt the adjacent edit through both mutation paths.
        proc.kill()
        proc.wait()
        os.close(fd)
        failure = ("struct Failure: LocalizedError {\n    let message: String\n"
                   "    init(_ message: String) { self.message = message }\n"
                   "    var errorDescription: String? { message }\n}\n")
        assert len(failure.encode()) == 160
        source = root / "Helper.swift"
        # Match the reported byte offsets with UTF-8 text before the selection.
        header = ("// Café " + "x" * 37 + "\n") * 25
        header += "//" + "x" * (1233 - len(header.encode()) - 3) + "\n"
        select_failure = b"\x1b<" + b"\x0e" * header.count("\n") + b"\x00" + b"\x0e" * 5
        original = header + failure + '\nfunc access() -> String {\n    switch status { default: return "unknown" }\n}\n'
        source.write_text(original)
        proc, fd = launch(source)
        wait(b"C-h help")
        # Start review manually and leave an existing suggestion below the selected declaration.
        os.write(fd, b"\x03\x05\x1b>// prior review\r" + select_failure + b"\x1bxchat-annotate\r")
        wait(b"chat finished", 210 if live else 10)
        os.write(fd, b"\x18o\x18\x13")
        wait(b"saved")
        tracked = Path(str(source) + ".edits").read_bytes()
        proposed = re.search(rb"\nproposed (\d+)\n", tracked)
        text = tracked[proposed.end():proposed.end() + int(proposed[1])].decode()
        assert source.read_text() == original
        assert text[text.index("\nfunc access"):] == original[original.index("\nfunc access"):] + "// prior review\n", text
        if not live:
            assert text.startswith(header + "// Exposes the supplied message") and text.count("// Exposes") == 1
            results = [m["content"] for m in sent[-1]["messages"] if m["role"] == "tool"]
            assert "Only annotation" in results[0] and "outside" in results[1] and "Staged 1" in results[2], results
        os.write(fd, b"\x03r\x18\x13")
        wait(b"saved")
        assert source.read_text() == original and not Path(str(source) + ".edits").exists()
        # A dirty source cannot start review or dispatch an annotation request.
        requests = len(sent)
        os.write(fd, b"x\x1bxchat-annotate\r")
        wait(b"save before starting suggestions")
        assert len(sent) == requests
        if not live:
            # Close review while the model is in flight, then deliver the previously valid proposal.
            proc.kill()
            proc.wait()
            os.close(fd)
            proc, fd = launch(source)
            wait(b"C-h help")
            # A chat initialization failure must leave the source out of review and retryable.
            instructions = root / ".agents.md"
            previous = instructions.read_bytes()
            instructions.write_bytes(b"\xff")
            os.write(fd, b"\x1bxchat-annotate\r")
            wait(b"cannot initialize chat")
            os.write(fd, b"\x18\x13")
            wait(b"saved")
            assert not Path(str(source) + ".edits").exists()
            instructions.write_bytes(previous)
            annotation_resume.clear()
            os.write(fd, select_failure + b"\x1bxchat-annotate\r")
            wait(b"chat running")
            os.write(fd, b"\x18o\x03r\x18\x13")
            wait(b"saved")
            os.write(fd, b"\x18o")
            annotation_resume.set()
            wait(b"chat finished")
            results = [m["content"] for m in sent[-1]["messages"] if m["role"] == "tool"]
            assert results and all("review changed" in result for result in results), results
            assert source.read_text() == original and not Path(str(source) + ".edits").exists()
            # A valid error event after a tool fragment interrupts the turn with Light's diagnostic.
            os.write(fd, b"\x1bxchat-new\r")
            wait(b"Enter sends")
            count = len(sent)
            os.write(fd, b"stream error fixture\r")
            wait(b"chat interrupted")
            os.write(fd, b"\x18\x13")
            wait(b"saved")
            archive = max(root.glob("*.editchat"), key=lambda path: path.stat().st_mtime_ns)
            last = json.loads(archive.read_bytes().split(b"\n", 1)[1])["messages"][-1]
            assert "Model emitted an invalid tool call" in last["partial"] and "failed" in last["partial"]
            assert len(sent) == count + 1
            os.write(fd, b"\x18\x02")
            assert b"unfinished.c" not in wait(b"buffers: k mark").split(b"\x1b[?25l\x1b[H")[-1]
    finally:
        annotation_resume.set()
        release.set()
        hold.set()
        proc.kill()
        proc.wait()
        os.close(fd)
        if not live:
            server.shutdown()
            server.server_close()
print("chat checks passed")
