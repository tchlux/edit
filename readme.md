<p align="center">
  <h1 align="center"><code>edit</code></h1>
</p>

<p align="center">
A tiny terminal text editor written in C.
<br>
Emacs-like keys, friendly batch commands, and just enough UI to stay out of the way.
</p>

`edit` is a small nano-like editor built directly on C11, libc, and termios.
It is meant to be easy to understand, easy to script, and comfortable for
basic source editing. The interactive editor uses familiar Emacs movement and
editing keys, while the command line interface makes it easy to render, search,
insert, replace, and test files without opening a terminal UI.


## INSTALLATION

Install or update the macOS app in `~/Applications`:

```sh
curl -fsSL https://github.com/tchlux/edit/raw/HEAD/install.sh | sh
```

This builds in a temporary directory, replaces `~/Applications/Edit.app`, and
opens it. If prompted to install Apple's Command Line Tools, finish that
installation and run the command again.

Build the terminal editor and the macOS app bundle:

```sh
sh ./build.sh
```

This produces:

- `./edit`, the terminal editor.
- `Edit.app`, a native macOS wrapper around the same editor.


## QUICK START

Open a file in the terminal:

```sh
./edit file.txt
```

Open the macOS app:

```sh
open Edit.app
```

Opening `Edit.app` without a document starts an unsaved `*scratch*` buffer in
the current directory. You can drag files or directories onto the app, or use
`File > Open...` to open them in app-owned windows. The app is an AppKit shell
with its own Dock icon and menu bar, but
the editor itself still runs in an embedded pseudo-terminal.

The modeline shows the file name and current `line:column`. The row below it
shows built-in key reminders. While help has focus, `Esc` or `C-g` returns
to the buffer it replaced.


## EVERYDAY KEYS

In the key descriptions below, `C-x` means Control-x. Press plain `Esc` before a
key when your terminal does not send Meta or Option key sequences reliably.

### Movement

- `C-l` recenter.
- `C-a` / `C-e` move to line start/end, using the visible row when wrapped.
- `C-v` / `Esc v` move by page.
- `Esc n` / `Esc p` move 10 lines.
- `Esc f` / `Esc b` move by word.
- `Esc <` / `Esc >` move to file start or end.
- `Esc g g` go to a line.

### Search and Replace

- `C-s` search forward.
- `C-r` search backward.
- Repeated `C-s` / `C-r` move to the next or previous match.
- `C-g` cancel the active prompt or search.
- `Esc %` query replace from point to the end of the file.

Search and query replace use regexes. Invalid regex input is searched as
literal text, so `*` finds literal asterisks. During query replace, `Space`
replaces the current match, `n` skips it, and `!` replaces the current and
remaining matches.

### Editing

- In code, `Enter` splits and indents the new line. `Tab` reindents the current
  line from the preceding code, and `Shift-Tab` removes one indentation level.
- `M-;` (or `Esc ;`) comments the selected lines. Repeat it to uncomment them.
- `C-q` quotes the next key for literal insertion.
- `C-k` cuts to the end of the line.
- `C-o` opens a new line after point.
- `C-t` transposes characters, swapping the preceding pair at line end.
- `C-space` sets the mark.
- `C-x C-p` selects the whole buffer.
- `M-Shift-u` (or `Esc U`) uppercases the word forward from point.
- `C-w` cuts the region.
- `Esc w` copies the region.
- `C-y` pastes the clipboard or kill.
- `Esc y` cycles the previous paste.
- `Esc d` / `Esc Delete` deletes a word.
- `Esc q` fills the current paragraph to column 70.

Large terminal pastes use bracketed paste when available, so pasted text is
inserted as one undoable edit.

### Files, Buffers, and Panes

- `C-x C-f` finds a file.
- `C-x b` switches immediately with one or two available buffers. With three or more,
  Enter accepts the highlighted default. Type a buffer name, a unique prefix, or
  a full path to choose another. Tab completes a unique match and `C-g` cancels.
  A running chat continues in the background. If an autosave fails, switching
  still succeeds and the edited buffer stays open. The buffer table grows
  on demand, including beyond 128 open buffers.
- `C-x k` kills the current virtual buffer.
- `C-x C-b` shows session buffers in the current pane, including from the
  switch prompt. Enter opens the selected buffer there. `C-g` returns to
  the previous buffer. In the list, `k` marks a row with `D`,
  `u` removes its mark, and `x` kills the marked buffers. Modified file and chat
  buffers are saved as with `C-x k`. A buffer that fails to save stays marked.
- `C-x C-s` saves.
- `C-x C-c` quits.
- `C-x 2` splits below.
- `C-x 3` splits right.
- `C-x o` moves to the other pane.
- `C-x 0` closes the current pane.
- `C-x 1` keeps one pane.

In `C-x C-f`, `Tab` shows sorted candidate names while keeping the cursor in
the find prompt. Typing filters the list immediately. Directories appear in
blue with a trailing `/`. When space permits, directories occupy the left
column and files the right; wider panes use two columns for each group, sorted
down each column. `C-x o` or a click focuses the candidates. Move with the usual
keys and press `Enter` to select, or click an entry while the pane is focused.
Selecting a directory refreshes the same pane with its contents and keeps
focus there. Typing returns to the prompt.
`C-g` cancels the find prompt and closes its temporary pane.

`C-x C-f` starts in the current file's parent directory and stores opened files
in `$HOME/.edit/recent`. Set `EDIT_RECENT` to override that path. Clean file
buffers auto-reload when the file changes on disk.

### Code completion

Use `M-x chat-completion` to stream code at the cursor.
With a selection, the proposed rewrite appears immediately after the original.
The cursor and selection stay in place. Any key stops generation and still
performs its usual action. One undo removes the generated text, including a
partial completion. As in Emacs, the command copies the selection or the
preceding 2,000 characters to the kill ring.

Edit sends the filename, first ten lines, and up to twenty lines on each side
of the cursor to the configured server. A rewrite also includes the complete selection.
Inline completion and chat both use the server’s default model initially.

Use `M-x chat-score-region` to score the selected text with Light. With no
selection, Edit selects the display row at the cursor and the rows immediately
above and below it, using the pane’s wrapping. Edit sends the full buffer
prefix before the selection and the selected text to `/v1/score`. Lower token
probabilities get stronger warm background colors. Move the cursor through the
region to see each token's probability in the minibuffer. The initial message
also shows the geometric mean. Use `M-x chat-clear-scores` to remove the
highlights in the current buffer. Editing the buffer also clears its scores.

Set `EDIT_COMPLETION_URL` to the full HTTP(S) chat completions endpoint. For a
persistent default shared by terminal launches and Finder launches of Edit.app,
put the URL alone on one line in `~/.edit/completion-url`. For example, a server
on this Mac might use `http://127.0.0.1:8081/v1/chat/completions`. An explicit
environment setting takes precedence. A fresh installation has no endpoint.
Saved `*.editchat` files are ignored by Git. If you choose another extension
when saving a conversation, keep that file outside published source trees.

The command lives in `completion.m`. The normal build enables it for both
the terminal and the app using the macOS SDK's Foundation and libcurl.
Run `python3 test-completion.py` for the local fixture or add `--live` to
complete, compile, and run a small C function against Light.

### Agent chat

`M-x chat-open` opens a word-wrapped chat on the right and focuses it. Type after
**You**. Enter sends the draft and Shift+Enter adds a newline. The agent
uses the same Light endpoint as inline completion. Each new chat captures
`~/.agents.md` as its system message. If the file is missing, Edit uses
a short built-in prompt.

From a saved source file, `M-x chat-annotate` tracks proposed edits and opens
a fresh chat in an existing other pane, splitting only a single-pane layout.
The source stays in place. Select `*Suggested Changes*` from the buffer list
to inspect the review. The chat receives the cursor position and exact selection. With no
selection, the agent reads the source and identifies the containing function.
It proposes comments by line within that scope. Edit checks the anchors,
formats the comment lines, and stages the batch as one undo step. A change to
the source or review while the agent works invalidates the batch. From the
source pane, `C-x C-s` saves the review to `.edits`, `C-c C-a` accepts it,
and `C-c r` rejects it. The annotation instructions, including when to add a
`WARNING:` comment, live in `chat-annotate.inc`.
In terminals that send identical bytes for Enter and Shift+Enter, use
`C-q C-j` to insert a line feed in the draft.

The pane shows the system prompt, messages, streamed thinking, tool names,
arguments, and results in distinct colors. The agent can inspect open buffers,
their live text, pane cursors and marks, replace a unique piece of text,
create a named buffer, and read Edit's built-in help. Its edits use the
target buffer's undo history. You can keep editing or reading other panes
while a response streams.

| In the chat | Action |
| --- | --- |
| `Enter` / `M-x chat-send` | Send the draft, or continue an interrupted turn with an empty draft |
| `C-g` | Stop this session's active generation |
| `C-c p` / `C-c n` | Jump to the previous or next transcript section |
| `C-s` / `C-r`, `Esc <` / `Esc >` | Search the transcript, or jump to its beginning or end |
| `M-x chat-new` | Start a separate session in a new buffer |
| `M-x chat-clear` | Clear the current conversation and draft, retaining its original system prompt |
| `C-x C-s` / `M-x chat-save-as` | Save to the buffer's numbered chat file, or choose a new path |
| `C-c k` / `M-x chat-kill` | Kill the chat buffer without saving |

Open a saved chat with `C-x C-f` or `./edit path`. Its single file contains
the system prompt, model, reasoning effort, tool definitions, messages,
thinking, tool-call IDs and arguments, results, and unsent draft. It can be
moved or renamed. Interrupted output stays visible. Opening the file never
re-executes a recorded tool call. On the next turn the tools see the buffers
currently open in Edit.

Run `python3 test-chat.py` for the loopback terminal test, or add `--live`
to exercise Light against temporary source files.

### Undo and Toggles

- `C-/`, `C-_`, or `C-x u` undo.
- `C-x r` redo.
- `C-c a` (`M-x align-regexp`) prompts for an Edit search pattern. Select the
  lines, enter a pattern such as `=`, and press Return to line up the first
  match on each line. One undo restores the original spacing.
- `C-c C-r` toggles read-only mode.
- `C-c C-w` cycles overflow, character wrap, and word wrap. `.md` and `.txt` files open with word wrap; other files default to overflow.
- In `Edit.app`, `C-x +` increases font size, `C-x _` (Shift-minus) decreases it,
  and `C-x )` (Shift-zero) resets it to 14 points. `C-x =` and `C-x -` also work.
  In a separate terminal, use that terminal’s font controls.
- `C-c x` opens the run prompt. Tab completes paths relative to the current
  file’s directory, where Enter runs the command. Edit remembers the command
  for that file. To prefill the prompt for files without a saved command, add
  a line to `~/.edit/config` with `run-default`, a tab, and the command
  (for example, `python3`). The cursor starts after a space, ready for an argument.
- `*run*` shows the local start time, command, and working directory, then
  streams highlighted output from a dedicated terminal. Python prints appear
  line by line. To cancel the command, focus `*run*` and press `C-g`. A single pane
  splits below in a tall window or to the right in a wide one. With several
  panes, Edit uses the smallest pane after the source in `C-x o` order.
  Ties go to the first match, and the search wraps when the source is last.

### Print Statements

- `C-c i` inserts an empty print statement and places the cursor inside the quotes.
- `C-c e` includes the filename and line number, ready for a message.
- `C-c v` prompts for a variable or expression and prints its label and value.
  These shortcuts support Python, JavaScript, C, C++, and Fortran. In C,
  choose the matching printf format (Enter accepts `%d` for an integer).

### Suggested Changes

- `C-c C-e` starts Suggested Changes mode. The original file is left untouched.
- `C-x C-s` saves the proposed document and comments to `file.edits`.
- `C-c c` edits the comment under the cursor. Outside a comment, it creates one
  for the selection or current line and starts Suggested Changes if needed.
  Pressing `C-g` in that first prompt cancels the new review and closes its pane.
  Clicking or typing in comment text on the right also opens the comment editor.
- `C-c d` deletes the comment nearest the cursor.
- `C-c ]` shows or hides the read-only Suggested Changes buffer on the right.
- `C-x o` focuses it for normal navigation and search. The focused pane controls
  the other pane's scroll position and active change/comment highlight.
- `C-c C-a` accepts all changes and writes the proposal to the original file.
- `C-c r` rejects all changes and restores the original file.

An existing `file.edits` resumes automatically when its recorded base exactly
matches the original. If the original changed externally, the sidecar is kept
untouched and the editor reports a conflict instead of applying it.


## BATCH USE

`edit` can also work as a tiny file-editing and rendering command:

```sh
./edit --print 1:1..2:1 file.txt
./edit --insert 1:1 "text" file.txt
./edit --delete 1:1..1:5 file.txt
./edit --replace 1:1..1:5 "text" file.txt
./edit --search 1:1 "regex" file.txt
./edit --render 10:80 file.txt
./edit --render-at 10:80 2:1 file.txt
./edit --render-keys 10:80 nf file.txt
./edit --render-keys-color 10:80 nf file.txt
./edit --render-color 10:80 file.txt
```

These commands are useful for tests, debugging, and language-model workflows
where the important thing is to see exactly what the editor would show.


## HIGHLIGHTING

`edit` includes default highlighting for C, Swift, Fortran, shell, Python,
Markdown, and plain text. Code files color comments, strings, numbers,
keywords, types, builtins, constants, preprocessor lines, decorators, variables,
operators, shell command substitutions, Python triple-quoted strings, and
f-string expressions. The default palette follows Emacs on a dark background.
Python uses cyan for keywords and `print`, light steel blue for builtins such
as `dict` and `str`, light salmon for strings, and aquamarine for constants.

Swift (`.swift`) highlights declarations, attributes, compiler directives,
nested block comments, and ordinary, multiline, and raw strings.

Markdown (`.md`, `.markdown`) and `.txt` files use Markdown highlighting by
default, with document colors for headings, links, URLs,
lists, blockquotes, code spans, code fences, emphasis markers, and TODO-style
labels. See `color-tests/` for sample files.

Use `M-x toggle-syntax-highlighting` and Enter to turn highlighting off or on
for the current buffer. `Esc x` also opens `M-x`. Type a command name, use Tab
to complete it, or press Tab twice to list all matching commands (an empty
prompt lists everything). `C-v` / `M-v` scroll the list; `Esc` or `C-g` cancels
and restores the file. The toggle lasts while the buffer is open.

Set `EDIT_GRAMMAR=path` to fully override highlighting with a line-based
grammar:

```txt
style comment 90
rule comment //.*
word keyword int return static
```


## CUSTOMIZATION

### Sessions

Interactive Edit snapshots its session on normal quit, window close, or termination
and restores it on the next launch without a file argument. This includes buffer
contents (including unsaved and scratch text), undo/redo, Suggested changes and
comments, split panes, cursor/scroll positions, selections, and the working
directory. The Mac app also restores its open windows, window sizes, and fonts.
Opening a file explicitly starts a separate session for that file.

- `M-x fresh-session` deletes the current snapshot and resets this window to an
  empty scratch buffer, discarding its unsaved edits. Other windows are unaffected.
- `M-x toggle-session-restore` turns automatic snapshots and restoration off or
  on. This preference persists across launches and applies to all windows.

Snapshots are private files under `~/.edit/`, replaced atomically at shutdown;
source files are only written when you save them. If a source file changed while
Edit was closed, its restored snapshot is marked modified to preserve your text.
Live tools and temporary command prompts restart. Force-kill and crashes cannot
save a new snapshot. `EDIT_SESSION=/path` selects an isolated snapshot;
`EDIT_SESSION=` disables snapshots for scripts and tests.

### Spelling

Interactive Edit checks visible prose automatically using an installed `aspell`
binary. It checks `.txt`, `.md`, and `.markdown` prose and source comments and
strings, skipping Markdown code, link destinations, URLs, paths, and technical
tokens containing digits or underscores. Checks run asynchronously after a
250 ms typing pause. The word being edited stays unmarked until the cursor
leaves it. Spelling remains active when syntax colors are disabled.

Misspellings have red underlines in the Mac app. Other terminals display an
underline; separate underline color depends on terminal support.

- `M-x toggle-spell-checking` toggles checking for the current buffer.
- `M-$` (`M-x spell-correct-word`) offers up to nine suggestions for the word at or
  immediately before the cursor in a temporary bottom pane. Choose with arrows and Enter, or a number;
  `i` permanently adds the word to your personal dictionary, as in Emacs;
  `Esc`/`C-g` cancels. Corrections are undoable and respect Suggested mode.
- `M-x spell-add-word` accepts the word permanently and verifies it was saved
  to the personal dictionary. Existing dictionary symlinks are preserved.

Right-click a word in the Mac app to choose an Aspell correction from the
native context menu, or choose **Add word** to save it to your personal
dictionary. Add word is also available when there are no suggestions. Existing comment actions remain available below it.
In terminals that forward mouse events, right-click opens the numbered
bottom preview while keeping the source visible. `C-x o` or a click switches
between panes; `Esc`/`C-g` or a replacement closes the preview and restores
the original layout. `M-x spell-correct-word` uses the same preview in both
interfaces.

Edit looks for Aspell on `PATH`, then `/opt/homebrew/bin/aspell` and
`/usr/local/bin/aspell`. Install it separately, for example with
`brew install aspell`. If unavailable, editing continues; toggle checking off
and on to retry after fixing a checker or dictionary error.

The default language is `en_US`. For English, Edit reuses `~/.aspell.en.pws`
when readable, including an existing Emacs dictionary; otherwise it uses
Aspell's configured personal dictionary. Optional environment overrides:

```sh
EDIT_ASPELL=/path/to/aspell
EDIT_SPELL_LANGUAGE=en_GB
EDIT_SPELL_DICTIONARY=/absolute/path/to/personal.pws
```

Custom grammar rules with scope `comment` or `string` identify prose too.
The built-in lexical scanner handles C-style block comments, Python multiline
strings, shell substitutions, and Fortran comments; it is not a full language
parser. Batch rendering commands do not start a spell checker.

### Editing

`M-q` fills a paragraph to column 70. In source comments it repeats the comment
prefix and indentation. Marker-only lines separate paragraphs, and extra
indentation after a comment marker preserves preformatted text such as tables.

Literal tabs display at width 3 by default. Set `EDIT_TAB_WIDTH` to another
positive integer to change that. Code indentation uses 4 spaces in Python,
2 in JavaScript, TypeScript and CSS, and the configured width in other
recognized source files. In plain text, `Tab` inserts spaces at the cursor.
Press `C-q Tab` for a literal tab byte.

On macOS, Option may enter Unicode or dead-key accents instead of Meta
commands. `edit` decodes known Option bytes for `f`, `b`, `d`, `w`, `v`, `n`,
`p`, `r`, `<`, `>`, `;`, and `%`, but plain `Esc` is the most reliable command
prefix.


## DEBUGGING

Record a UI log from inside the editor:

```txt
Esc r
```

Recording continues until the next plain `Esc`, then prompts for a note.

Render a terminal view without opening the editor:

```sh
python3 ./tui_view.py 10:80 '<down><right>' file.txt
```

Inspect raw key bytes from your terminal:

```sh
./keydump.sh
```

## Regex slice matching

The vendored `regex.c` is synchronized with tchlux/regex commit `313ec2e`
(`matchan`, bounded aggregate matching), including the literal-star-set
unanchored-search fix in `c39ca86`. `build.sh` still refreshes this file from
`../regex/regex/regex.c` when that checkout is present; keep that checkout at
this version or newer.

Custom grammar rules match directly against the supplied line slice through
`matchan`; highlighting no longer allocates or copies a temporary terminated
line. Existing overlapping matches, rule precedence, early-NUL behavior, and
span clipping are unchanged. Default highlighting also avoids that formerly
unused allocation. Match results still own their arrays and are freed normally.

Run the portable grammar integration tests independently of the macOS app:

```sh
sh test-grammar.sh
```

`test.sh` includes this check after building and synchronizing the vendored
regex, at the end of the full application tests. The standalone
check covers nonterminated slices, line-boundary anchors, overlapping and
nullable patterns, embedded NUL, rule precedence, spell attributes, default
highlighting, and the vendored literal-star regression. To use sanitizers:

```sh
CFLAGS='-std=c11 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer' sh test-grammar.sh
```
