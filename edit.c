// ___________________________________________________________________
//                            edit.c
//
// DESCRIPTION
//  A small C11 terminal text editor with Emacs-like keybindings and
//  batch editing commands for shell and language-model use.
//
// USAGE
//    edit file
//    edit --print  line:col..line:col file
//    edit --insert line:col text file
//    edit --delete line:col..line:col file
//    edit --replace line:col..line:col text file
//    edit --search line:col regex file
//    edit --render rows:cols file
//    edit --render-at rows:cols line:col file
//    edit --render-keys rows:cols keys file
//    edit --render-keys-color rows:cols keys file
//    edit --render-color rows:cols file
//
// COMPILATION
//    sh build.sh  (includes Light completions)
//    cc -std=c11 -Wall -Wextra -pedantic -O2 -o edit edit.c grammar.c regex.c
// ___________________________________________________________________

#include "grammar.h"
#include "completion.h"
#ifdef EDIT_COMPLETION
#include "chat.h"
#endif

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <wchar.h>
#include <wctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <termios.h>
#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif
#include <time.h>
#include <unistd.h>

void match(const char * regex, const char * string, int * start, int * end);

#define KEY_CTRL(c) ((c) & 0x1f)
#define KEY_META(c) (2000 + (c))
#define KEY_BACKSPACE 127
#define KEY_ENTER 13
#define KEY_ESC 27
#define KEY_UP 1000
#define KEY_DOWN 1001
#define KEY_RIGHT 1002
#define KEY_LEFT 1003
#define KEY_PASTE_START 1004
#define KEY_PASTE_END 1005
#define KEY_MOUSE 1006
#define KEY_SPELL_MENU 1007
#define KEY_SPELL_PICK 1008
#define KEY_SHIFT_ENTER 1009
#define KEY_BACKTAB 1010
#define GAP_SIZE 4096
#define STATUS_SIZE 160
#define COMMAND_SIZE 1024
#define HISTORY_INITIAL 128
#define PASTE_FALLBACK_MAX 65536
#define PATH_SIZE PATH_MAX
#define RECENT_MAX 16
#define KILL_RING_MAX 16
#define DEFAULT_TAB_WIDTH 3
#define RUN_OUTPUT_MAX (1024 * 1024)
#define FILL_COLUMN 70
#define BASE_SGR "38;2;224;224;224;48;2;32;32;32"
#define SEARCH_SGR "48;2;68;68;68"
#define SEARCH_CURRENT_SGR "48;2;98;98;98"
#define REGION_SGR "7"
#define SCORE_MARK_ATTR 16
#define SEARCH_BLINK_MS 500
#define STATUS_TIMEOUT_MS 3000
#define META_REPEAT_MS 1000
#define ARROW_BATCH_MAX 128
#define WHEEL_FRAME_MS 16
#define WHEEL_IDLE_MS 120
#define HELP_HINT "C-h help"
#define DEFAULT_STATUS "C-s/C-r search, C-g cancel, Esc r debug"
#define PANE_DIVIDER "│"
#define REPLACE_SEARCH 1
#define REPLACE_WITH 2
#define REPLACE_QUERY 3
#define PANE_MAX 8
#define LAYOUT_MAX (PANE_MAX * 2 - 1)
#define COMMENT_MAX 64
#define COMMENT_SIZE (64 * 1024)
#define CHANGE_SGR "38;2;130;230;150;48;2;38;68;45"
#define DELETE_SGR "9;38;2;235;145;145;48;2;62;38;38"
#define COMMENT_SGR "48;2;54;50;34"
#define COMMENT_ACTIVE_SGR "48;2;76;66;35"
#define SPELL_CACHE_SIZE 4096
#define SPELL_WORD_SIZE 256
#define SPELL_REPLY_SIZE 16384

enum { HIST_INSERT, HIST_DELETE };
enum { TRACK_SAME, TRACK_INSERT, TRACK_DELETE };
enum { LAYOUT_ROWS, LAYOUT_COLS };
enum { LAYOUT_LEAF = -1 };
enum { BUFFER_FILE, BUFFER_SCRATCH, BUFFER_LIST, BUFFER_HELP, BUFFER_RUN, BUFFER_FIND, BUFFER_REVIEW, BUFFER_SPELL };
enum { INPUT_NONE, INPUT_LINE, INPUT_VARIABLE, INPUT_C_FORMAT, INPUT_ALIGN };
enum { ACTION_OTHER, ACTION_KILL, ACTION_YANK };

typedef struct {
  int kind;
  size_t pos;
  size_t len;
  char * text;
  unsigned group;
} history;

typedef struct {
  int kind;
  char * text;
  size_t len;
} track_atom;

typedef struct {
  size_t start;
  size_t end;
  char * text;
} edit_comment;

enum { REVIEW_PLAIN, REVIEW_HEAD, REVIEW_COMMENT_HEAD, REVIEW_META,
       REVIEW_ADD, REVIEW_DELETE, REVIEW_COMMENT };

typedef struct {
  char * text;
  int style;
  size_t anchor;
  size_t end;
  size_t offset;
  int section;
} review_row;

typedef struct { size_t pos, col; } column_point;
typedef struct { size_t pos, block, swift_hashes, python_depth; char quote, fence, interpolation; } syntax_point;
typedef struct { size_t start, next; bool full, newline; } wrap_point;

struct buffer {
  void *chat;
  size_t chat_start;
  char * data;
  char * path;
  size_t cap;
  size_t gap_a;
  size_t gap_b;
  size_t cursor;
  size_t top;
  off_t disk_size;
  time_t disk_mtime;
  history * history;
  int n_history;
  int history_cap;
  int undo_at;
  int redo_end;
  int clean_at;
  unsigned history_group;
  int suggested_history_start;
  track_atom * atoms;
  int n_atoms;
  int atoms_cap;
  bool dirty;
  bool kill_mark;
  bool read_only;
  int kind;
  size_t run_header_end;
  int find_group_columns;
  int find_dir_width;
  int find_file_width;
  char * base;
  size_t base_len;
  edit_comment comments[COMMENT_MAX];
  int n_comments;
  bool suggested;
  bool comments_visible;
  review_row * review;
  int n_review;
  int review_source;
  int review_selected;
  unsigned review_version;
  // Reuse source-line highlighting and sparse position checkpoints while scrolling.
  char * render_text;
  grammar_span * render_spans;
  size_t render_start, render_end, render_next;
  int render_n_spans;
  bool render_highlighted;
  bool highlighting_off;
  bool spelling_off;
  score_token * scores;
  size_t n_scores;
  unsigned long revision;
  long long edited_ms;
  bool spelling_editing;
  size_t spelling_start, spelling_end;
  column_point * columns;
  size_t n_columns, columns_cap, columns_start;
  int columns_tab;
  syntax_point * syntax;
  size_t n_syntax, syntax_cap;
  wrap_point * wrapped;
  size_t n_wrapped, wrapped_cap, wrapped_start, wrapped_width;
  int wrapped_mode, wrapped_tab;
  size_t counted_pos, counted_line, counted_col;
  size_t known_line_start, known_line_through;
};

typedef struct {
  int buffer;
  // Cursor positions are byte offsets between bytes in the logical buffer.
  size_t cursor;
  size_t top;
  size_t left_col;
  size_t preferred_col;
  size_t wrap_end; // C-e can place point on the earlier side of a wrap boundary.
  size_t mark;
  int recenter; // 0: normal, 1-3: C-l cycle, -1: keep the recentered viewport
  int return_buffer;
  bool mark_active;
  bool mouse_mark;
  int wrap; // 0: overflow, 1: characters, 2: words
} pane;

typedef struct {
  char * data;
  size_t len;
  size_t cap;
} output;

static void out_add(output * o, const char * s, size_t n);
static void out_s(output * o, const char * s);
static void out_f(output * o, const char * fmt, ...);

typedef int (*command_fn)(edit_state * e, int key);
static void track_rebuild(buffer * b);

typedef struct {
  int keys[2];
  int n_keys;
  command_fn fn;
  const char * name;
} binding;

typedef struct {
  int split;
  int pane;
  int first;
  int second;
} layout_node;

typedef struct {
  int row;
  int col;
  int rows;
  int cols;
} pane_rect;

typedef struct {
  int key;
  unsigned char raw[33]; // Escape plus the longest sequence read_key_event can consume.
  int n_raw;
  int mouse_button;
  bool wheel;
  int mouse_row;
  int mouse_col;
  unsigned spell_request;
  int spell_choice;
  long long start_ms;
  long long end_ms;
  char kind[24];
} key_event;

typedef struct {
  const char * label;
  char * text;
  size_t * len;
  size_t * pos;
  size_t cap;
} prompt_slot;

typedef struct {
  char * word;
  char * suggestions;
  unsigned seen;
  int result; // 0: unchecked, 1: accepted, 2: misspelled
} spell_word;

typedef struct {
  pid_t pid;
  int input, output;
  bool live, failed, header, redraw;
  int config_stage;
  spell_word * cache;
  unsigned frame;
  int pending, next;
  output send;
  size_t sent, received;
  char reply[SPELL_REPLY_SIZE];
  long long started_ms;
  bool choosing, adding, pending_add;
  bool native;
  unsigned request;
  int origin_pane, preview_pane;
  pane origin;
  unsigned long revision;
  size_t start, end;
  char word[SPELL_WORD_SIZE];
  char dictionary[PATH_SIZE];
  char * choices[9];
  int n_choices, choice;
} spell_state;

struct edit_state {
  buffer initial_buffers[2];
  buffer *buffers;
  size_t buffer_capacity;
  pane panes[PANE_MAX];
  layout_node layout_nodes[LAYOUT_MAX];
  int n_buffers;
  int n_panes;
  int n_layout_nodes;
  int layout_root;
  int active_pane;
  int layout;
  int rows;
  int cols;
  int tab_width;
  int prefix;
  bool search_prompt;
  bool search_reverse;
  bool search_reuse;
  char search[STATUS_SIZE];
  size_t search_len;
  size_t search_pos;
  int replace_phase;
  char replace[STATUS_SIZE];
  size_t replace_len;
  size_t replace_pos;
  size_t replace_start;
  size_t replace_end;
  bool find_prompt, chat_save_as;
  int switch_default;
  bool find_home;
  char find_path[PATH_SIZE];
  size_t find_len;
  size_t find_pos;
  bool find_mkdir_prompt;
  char find_mkdir_dir[PATH_SIZE];
  char find_mkdir_target[PATH_SIZE];
  int find_origin_pane;
  int find_pane;
  bool find_created_pane;
  bool command_prompt;
  bool command_tab;
  bool command_list;
  pane command_return;
  char command[STATUS_SIZE];
  size_t command_len, command_pos;
  pid_t run_pid;
  int run_fd;
  size_t run_remaining;
  bool run_truncated, run_prompt;
  char run_cmd[COMMAND_SIZE];
  size_t run_len;
  size_t run_pos;
  int input_prompt;
  char input_text[COMMAND_SIZE], print_variable[COMMAND_SIZE];
  size_t input_len;
  size_t input_pos;
  bool comment_prompt, comment_started_review;
  bool review_expand_pending;
  bool mouse_down;
  int mouse_pane;
  char comment[COMMENT_SIZE];
  size_t comment_len;
  size_t comment_pos;
  size_t comment_start;
  size_t comment_end;
  int comment_source;
  int comment_edit;
  char status[STATUS_SIZE];
  long long status_ms;
  char footer[STATUS_SIZE];
  bool quit;
  bool quit_confirm;
  bool raw;
  int meta_repeat_key;
  long long meta_repeat_ms;
  output input;
  output kill_ring[KILL_RING_MAX];
  int n_kills;
  int kill_head;
  int last_action;
  int yank_index;
  size_t yank_start;
  size_t yank_len;
  char * prompt_mark_text;
  char * prompt_overflow;
  size_t prompt_mark;
  bool prompt_mark_active;
  bool debug_recording;
  bool debug_note_prompt;
  FILE * debug_log;
  char debug_path[PATH_SIZE];
  char debug_note[STATUS_SIZE];
  size_t debug_note_len;
  size_t debug_note_pos;
  unsigned debug_event;
  struct termios saved_termios;
  struct termios raw_termios;
  grammar grammar;
  bool has_grammar;
  spell_state spell;
};

static int env_tab_width(void) {
  const char * s = getenv("EDIT_TAB_WIDTH");
  char * end = NULL;
  long n = s ? strtol(s, &end, 10) : 0;
  return (s != NULL && end > s && *end == '\0' && n > 0 && n < 1000) ?
    (int) n : DEFAULT_TAB_WIDTH;
}

static long long now_ms(void);
static void spell_close(edit_state * e);

static size_t env_run_output_max(void) {
  const char * s = getenv("EDIT_RUN_OUTPUT_MAX");
  char * end = NULL;
  unsigned long n = s ? strtoul(s, &end, 10) : 0;
  return (s != NULL && end > s && *end == '\0' && n > 0) ?
    (size_t) n : RUN_OUTPUT_MAX;
}

static int default_wrap(const char * path) {
  const char * ext = strrchr(path, '.');
  return ext && (strcmp(ext, ".md") == 0 || strcmp(ext, ".txt") == 0) ? 2 : 0;
}

static void init_state(edit_state * e) {
  memset(e, 0, sizeof(*e));
  e->buffers = e->initial_buffers;
  e->buffer_capacity = sizeof(e->initial_buffers) / sizeof(buffer);
  setlocale(LC_CTYPE, "");
  e->layout_nodes[0] = (layout_node){LAYOUT_LEAF, 0, -1, -1};
  e->n_layout_nodes = 1;
  e->layout_root = 0;
  e->tab_width = env_tab_width();
  e->yank_index = -1;
  e->switch_default = -1;
  e->find_origin_pane = -1;
  e->find_pane = -1;
  e->spell.input = e->spell.output = e->spell.pending = -1;
  e->spell.preview_pane = -1;
}

// Growing the table can move its records. Keep buffer indices across calls that open buffers.
static bool reserve_buffer_slot(edit_state *e, int index) {
  size_t count = (size_t)index + 1;
  if (count <= e->buffer_capacity) return true;
  size_t cap = e->buffer_capacity < 128 ? 128 : e->buffer_capacity * 2;
  if (cap < count) cap = count;
  if (cap > INT_MAX || cap > SIZE_MAX / sizeof(buffer)) return false;
  buffer *more = calloc(cap, sizeof(buffer));
  if (!more) return false;
  memcpy(more, e->buffers, e->buffer_capacity * sizeof(buffer));
  if (e->buffers != e->initial_buffers) free(e->buffers);
  else memset(e->initial_buffers, 0, sizeof(e->initial_buffers));
  e->buffers = more;
  e->buffer_capacity = cap;
  return true;
}

static char * _dup(const char * s) {
  size_t n = strlen(s) + 1;
  char * out = malloc(n);
  if (out != NULL) memcpy(out, s, n);
  return out;
}

static size_t buffer_len(buffer * b) {
  return b->cap - (b->gap_b - b->gap_a);
}

char buffer_at(buffer * b, size_t i) {
  return (i < b->gap_a) ? b->data[i] : b->data[i + (b->gap_b - b->gap_a)];
}

static void buffer_free(buffer * b);

static int buffer_blank_kind(buffer * b, const char * path, int kind) {
  b->cap = GAP_SIZE;
  b->data = calloc(b->cap, 1);
  b->path = _dup(path);
  if (b->data == NULL || b->path == NULL) {
    buffer_free(b);
    return -1;
  }
  b->gap_a = 0;
  b->gap_b = b->cap;
  b->cursor = 0;
  b->top = 0;
  b->disk_size = 0;
  b->disk_mtime = 0;
  b->redo_end = 0;
  b->clean_at = 0;
  b->dirty = false;
  b->read_only = false;
  b->kind = kind;
  return 0;
}

static int buffer_blank(buffer * b, const char * path) {
  return buffer_blank_kind(b, path, BUFFER_FILE);
}

static int buffer_scratch(buffer * b) {
  return buffer_blank_kind(b, "*scratch*", BUFFER_SCRATCH);
}

#ifdef EDIT_COMPLETION
static int chat_decode(buffer *b);
#endif

static int buffer_load_raw(buffer * b, const char * path) {
  FILE * f = fopen(path, "rb");
  if (f == NULL) {
    if (errno == ENOENT) return buffer_blank(b, path);
    return -1;
  }

  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return -1;
  }
  long n = ftell(f);
  if (n < 0) {
    fclose(f);
    return -1;
  }
  rewind(f);

  b->cap = (size_t) n + GAP_SIZE;
  b->data = malloc(b->cap);
  b->path = _dup(path);
  if (b->data == NULL || b->path == NULL) {
    buffer_free(b);
    fclose(f);
    return -1;
  }
  b->gap_a = 0;
  b->gap_b = GAP_SIZE;
  if (fread(b->data + b->gap_b, 1, (size_t) n, f) != (size_t) n) {
    buffer_free(b);
    fclose(f);
    return -1;
  }
  fclose(f);

  struct stat st;
  if (stat(path, &st) == 0) {
    b->disk_size = st.st_size;
    b->disk_mtime = st.st_mtime;
  } else {
    b->disk_size = 0;
    b->disk_mtime = 0;
  }
  b->cursor = 0;
  b->top = 0;
  b->redo_end = 0;
  b->clean_at = 0;
  b->dirty = false;
  b->read_only = false;
  b->kind = BUFFER_FILE;
  return 0;
}

static int buffer_load(buffer *b, const char *path) {
  if (buffer_load_raw(b,path)) return -1;
#ifdef EDIT_COMPLETION
  if (chat_decode(b)) { buffer_free(b); return -1; }
#endif
  return 0;
}

static void history_free_buffer(buffer * b) {
  for (int i = 0; i < b->n_history; i++) free(b->history[i].text);
  free(b->history);
  b->history = NULL;
  b->n_history = 0;
  b->history_cap = 0;
  b->undo_at = 0;
  b->redo_end = 0;
  b->clean_at = 0;
}

static void track_clear(buffer * b) {
  for (int i = 0; i < b->n_atoms; i++) free(b->atoms[i].text);
  free(b->atoms);
  b->atoms = NULL;
  b->n_atoms = b->atoms_cap = 0;
}

static void buffer_invalidate_render(buffer * b) {
  b->revision++;
  free(b->render_text);
  free(b->render_spans);
  b->render_text = NULL;
  b->render_spans = NULL;
  b->render_highlighted = false;
  b->n_columns = b->n_syntax = b->n_wrapped = 0;
  b->counted_pos = b->counted_line = b->counted_col = 0;
  b->known_line_start = b->known_line_through = 0;
}

// Token offsets and probabilities belong to the text that was scored.
void buffer_set_scores(buffer * b, score_token * scores, size_t count) {
  free(b->scores);
  b->scores = scores;
  b->n_scores = count;
}

static void buffer_free(buffer * b) {
#ifdef EDIT_COMPLETION
  if (b->chat) chat_close(b->chat);
#endif
  buffer_invalidate_render(b);
  free(b->scores);
  free(b->columns);
  free(b->syntax);
  free(b->wrapped);
  history_free_buffer(b);
  track_clear(b);
  for (int i = 0; i < b->n_comments; i++) free(b->comments[i].text);
  for (int i = 0; i < b->n_review; i++) free(b->review[i].text);
  free(b->review);
  free(b->base);
  free(b->data);
  free(b->path);
  unsigned long revision = b->revision;
  memset(b, 0, sizeof(*b));
  b->revision = revision;
}

static void run_poll(edit_state * e, bool cancel);

static void buffers_free(edit_state * e) {
  run_poll(e, true);
  spell_close(e);
  if (e->spell.cache) {
    for (int i = 0; i < SPELL_CACHE_SIZE; i++) {
      free(e->spell.cache[i].word);
      free(e->spell.cache[i].suggestions);
    }
    free(e->spell.cache);
    e->spell.cache = NULL;
  }
  for (int i = 0; i < e->spell.n_choices; i++) free(e->spell.choices[i]);
  e->spell.n_choices = 0;
  for (size_t i = 0; i < e->buffer_capacity; i++) buffer_free(&e->buffers[i]);
  if (e->buffers != e->initial_buffers) free(e->buffers);
  e->buffers = e->initial_buffers;
  e->buffer_capacity = sizeof(e->initial_buffers) / sizeof(buffer);
  e->n_buffers = 0;
}

static int buffer_save_source(buffer * b) {
  if (b->kind != BUFFER_FILE) return -1;
  size_t n = strlen(b->path) + 12;
  char * tmp = malloc(n);
  if (tmp == NULL) return -1;
  snprintf(tmp, n, "%s.tmp.XXXXXX", b->path);

  int fd = mkstemp(tmp);
  if (fd < 0) {
    free(tmp);
    return -1;
  }

  FILE * f = fdopen(fd, "wb");
  if (f == NULL) {
    close(fd);
    unlink(tmp);
    free(tmp);
    return -1;
  }
  bool ok;
#ifdef EDIT_COMPLETION
  if (b->chat) {
    size_t len = 0;
    char *archive = chat_archive(b, &len);
    ok = archive && fwrite(archive, 1, len, f) == len;
    free(archive);
  } else
#endif
  {
    size_t tail = b->cap - b->gap_b;
    ok = fwrite(b->data, 1, b->gap_a, f) == b->gap_a &&
         fwrite(b->data + b->gap_b, 1, tail, f) == tail;
  }
  if (fclose(f)) ok = false;
  // Two windows may independently choose the same new chat filename.
  if (ok && b->chat && !b->disk_mtime) { ok = link(tmp,b->path) == 0; unlink(tmp); }
  else if (ok) ok = rename(tmp,b->path) == 0;
  if (!ok) { unlink(tmp); free(tmp); return -1; }
  free(tmp);
  struct stat st;
  if (stat(b->path, &st) == 0) {
    b->disk_size = st.st_size;
    b->disk_mtime = st.st_mtime;
  }
  b->clean_at = b->undo_at;
  b->dirty = false;
  return 0;
}

static char * buffer_text(buffer * b, size_t * n) {
  *n = buffer_len(b);
  char * s = malloc(*n ? *n : 1);
  if (s == NULL) return NULL;
  for (size_t i = 0; i < *n; i++) s[i] = buffer_at(b, i);
  return s;
}

static int write_atomic(const char * path, const char * data, size_t len) {
  size_t n = strlen(path) + 12;
  char * tmp = malloc(n);
  if (tmp == NULL) return -1;
  snprintf(tmp, n, "%s.tmp.XXXXXX", path);
  int fd = mkstemp(tmp);
  if (fd < 0) return free(tmp), -1;
  FILE * f = fdopen(fd, "wb");
  int rc = f == NULL;
  if (f == NULL) close(fd);
  else {
    if (fwrite(data, 1, len, f) != len) rc = 1;
    if (fclose(f) != 0) rc = 1;
  }
  if (! rc && rename(tmp, path) != 0) rc = 1;
  if (rc) unlink(tmp);
  free(tmp);
  return rc ? -1 : 0;
}

static int edits_path(buffer * b, char * path, size_t n) {
  return snprintf(path, n, "%s.edits", b->path) < (int) n ? 0 : -1;
}

static int buffer_save_edits(buffer * b) {
  output o = {0};
  size_t proposed_len;
  char * proposed = buffer_text(b, &proposed_len);
  char path[PATH_SIZE + 8];
  if (proposed == NULL || edits_path(b, path, sizeof(path)) != 0)
    return free(proposed), -1;
  out_f(&o, "EDIT-SUGGESTIONS 2\nbase %zu\n", b->base_len);
  out_add(&o, b->base, b->base_len);
  out_f(&o, "\nproposed %zu\n", proposed_len);
  out_add(&o, proposed, proposed_len);
  int changes = b->undo_at - b->suggested_history_start;
  if (changes < 0) changes = 0;
  out_f(&o, "\nchanges %d\n", changes);
  for (int i = b->suggested_history_start; i < b->undo_at; i++) {
    history * h = &b->history[i];
    out_f(&o, "%s %zu %zu %u\n", h->kind == HIST_INSERT ? "insert" : "delete",
          h->pos, h->len, h->group);
    out_add(&o, h->text, h->len);
    out_s(&o, "\n");
  }
  out_f(&o, "comments %d\n", b->n_comments);
  for (int i = 0; i < b->n_comments; i++) {
    edit_comment * c = &b->comments[i];
    size_t len = strlen(c->text);
    size_t start = c->start < proposed_len ? c->start : proposed_len;
    size_t end = c->end < proposed_len ? c->end : proposed_len;
    if (end < start) end = start;
    out_f(&o, "comment %zu %zu %zu\n", c->start, c->end, len);
    out_add(&o, c->text, len);
    out_f(&o, "\nselected %zu\n", end - start);
    out_add(&o, proposed + start, end - start);
    out_s(&o, "\n");
  }
  int rc = write_atomic(path, o.data, o.len);
  free(proposed);
  free(o.data);
  if (rc == 0) {
    b->clean_at = b->undo_at;
    b->dirty = false;
  }
  return rc;
}

static int buffer_save(buffer * b) {
  return b->suggested ? buffer_save_edits(b) : buffer_save_source(b);
}

static int buffer_gap(buffer * b, size_t need) {
  if (b->gap_b - b->gap_a >= need) return 0;

  size_t len = buffer_len(b);
  size_t cap = b->cap * 2 + need + GAP_SIZE;
  char * data = malloc(cap);
  if (data == NULL) return -1;

  size_t tail = b->cap - b->gap_b;
  memcpy(data, b->data, b->gap_a);
  memcpy(data + cap - tail, b->data + b->gap_b, tail);
  free(b->data);
  b->data = data;
  b->cap = cap;
  b->gap_b = cap - tail;
  return (buffer_len(b) == len) ? 0 : -1;
}

static void buffer_move_gap(buffer * b, size_t pos) {
  size_t len = buffer_len(b);
  if (pos > len) pos = len;

  if (pos < b->gap_a) {
    size_t n = b->gap_a - pos;
    memmove(b->data + b->gap_b - n, b->data + pos, n);
    b->gap_a = pos;
    b->gap_b -= n;
  } else if (pos > b->gap_a) {
    size_t n = pos - b->gap_a;
    memmove(b->data + b->gap_a, b->data + b->gap_b, n);
    b->gap_a += n;
    b->gap_b += n;
  }
}

static int buffer_insert(buffer * b, size_t pos, const char * s, size_t n) {
  buffer_move_gap(b, pos);
  if (buffer_gap(b, n) != 0) return -1;
  buffer_invalidate_render(b);
  buffer_set_scores(b, NULL, 0);
  memcpy(b->data + b->gap_a, s, n);
  b->gap_a += n;
  b->dirty = true;
  b->edited_ms = now_ms();
  b->spelling_editing = true;
  b->spelling_start = b->spelling_end = pos + n;
  return 0;
}

static void buffer_delete(buffer * b, size_t start, size_t end) {
  b->edited_ms = now_ms();
  b->spelling_editing = true;
  b->spelling_start = b->spelling_end = start;
  buffer_invalidate_render(b);
  buffer_set_scores(b, NULL, 0);
  size_t len = buffer_len(b);
  if (start > len) start = len;
  if (end > len) end = len;
  if (end < start) end = start;
  buffer_move_gap(b, start);
  b->gap_b += end - start;
  b->dirty = true;
}

static int parse_size_line(char ** p, char * end, const char * label, size_t * value) {
  int used = 0;
  if (*p >= end || sscanf(*p, label, value, &used) != 1 || used <= 0 || *p + used > end)
    return -1;
  *p += used;
  return 0;
}

static int buffer_resume_edits(buffer * b) {
  if (b->chat) return 0;
  char path[PATH_SIZE + 8];
  if (edits_path(b, path, sizeof(path)) != 0) return -1;
  FILE * f = fopen(path, "rb");
  if (f == NULL) return errno == ENOENT ? 0 : -1;
  if (fseek(f, 0, SEEK_END) != 0) return fclose(f), -1;
  long file_len = ftell(f);
  if (file_len < 0) return fclose(f), -1;
  rewind(f);
  char * data = malloc((size_t) file_len + 1);
  if (data == NULL) return fclose(f), -1;
  if (fread(data, 1, (size_t) file_len, f) != (size_t) file_len)
    return fclose(f), free(data), -1;
  fclose(f);
  data[file_len] = '\0';

  char * p = data;
  char * end = data + file_len;
  const char * header1 = "EDIT-SUGGESTIONS 1\n";
  const char * header2 = "EDIT-SUGGESTIONS 2\n";
  bool v2 = (size_t) file_len >= strlen(header2) &&
    memcmp(p, header2, strlen(header2)) == 0;
  const char * header = v2 ? header2 : header1;
  if ((size_t) file_len < strlen(header) || memcmp(p, header, strlen(header)) != 0)
    return free(data), -1;
  p += strlen(header);
  size_t base_len = 0;
  size_t proposed_len = 0;
  // Consume exactly the header newline. The payload can itself start with whitespace.
  if (parse_size_line(&p, end, "base %zu%*1[\n]%n", &base_len) != 0 ||
      base_len > (size_t) (end - p)) return free(data), -1;
  char * base = p;
  p += base_len;
  if (p >= end || *p++ != '\n' ||
      parse_size_line(&p, end, "proposed %zu%*1[\n]%n", &proposed_len) != 0 ||
      proposed_len > (size_t) (end - p)) return free(data), -1;
  char * proposed = p;
  p += proposed_len;
  if (p >= end || *p++ != '\n') return free(data), -1;
  history * loaded = NULL;
  int n_loaded = 0;
  if (v2) {
    int used = 0;
    if (sscanf(p, "changes %d\n%n", &n_loaded, &used) != 1 || used <= 0 ||
        n_loaded < 0 || n_loaded > 100000) return free(data), -1;
    p += used;
    loaded = calloc((size_t) n_loaded, sizeof(history));
    if (n_loaded && loaded == NULL) return free(data), -1;
    for (int i = 0; i < n_loaded; i++) {
      char kind[8];
      unsigned group;
      used = 0;
      if (sscanf(p, "%7s %zu %zu %u%*1[\n]%n", kind, &loaded[i].pos,
                 &loaded[i].len, &group, &used) != 4 || used <= 0 ||
          loaded[i].len > (size_t) (end - (p + used)))
        return free(loaded), free(data), -1;
      p += used;
      loaded[i].kind = strcmp(kind, "insert") == 0 ? HIST_INSERT :
        strcmp(kind, "delete") == 0 ? HIST_DELETE : -1;
      if (loaded[i].kind < 0) return free(loaded), free(data), -1;
      loaded[i].group = group;
      loaded[i].text = malloc(loaded[i].len ? loaded[i].len : 1);
      if (loaded[i].text == NULL) return free(loaded), free(data), -1;
      memcpy(loaded[i].text, p, loaded[i].len);
      p += loaded[i].len;
      if (p >= end || *p++ != '\n') return free(loaded), free(data), -1;
    }
  }
  int n_comments = 0;
  int used = 0;
  if (sscanf(p, "comments %d\n%n", &n_comments, &used) != 1 || used <= 0 ||
      n_comments < 0 || n_comments > COMMENT_MAX) return free(data), -1;
  p += used;

  size_t current_len;
  char * current = buffer_text(b, &current_len);
  if (current == NULL) return free(data), -1;
  if (current_len != base_len || memcmp(current, base, base_len) != 0)
    return free(current), free(data), 1;
  free(current);

  if (! v2) {
    size_t prefix = 0;
    while (prefix < base_len && prefix < proposed_len && base[prefix] == proposed[prefix]) prefix++;
    size_t suffix = 0;
    while (suffix < base_len - prefix && suffix < proposed_len - prefix &&
           base[base_len - suffix - 1] == proposed[proposed_len - suffix - 1]) suffix++;
    size_t deleted = base_len - prefix - suffix;
    size_t inserted = proposed_len - prefix - suffix;
    n_loaded = (deleted ? 1 : 0) + (inserted ? 1 : 0);
    loaded = calloc((size_t) n_loaded, sizeof(history));
    int at = 0;
    if (deleted) {
      loaded[at] = (history){HIST_DELETE, prefix, deleted, NULL, 1};
      loaded[at].text = malloc(deleted);
      memcpy(loaded[at++].text, base + prefix, deleted);
    }
    if (inserted) {
      loaded[at] = (history){HIST_INSERT, prefix, inserted, NULL, 1};
      loaded[at].text = malloc(inserted);
      memcpy(loaded[at].text, proposed + prefix, inserted);
    }
  }

  b->base = malloc(base_len ? base_len : 1);
  if (b->base == NULL) return free(data), -1;
  memcpy(b->base, base, base_len);
  b->base_len = base_len;
  buffer_delete(b, 0, buffer_len(b));
  if (buffer_insert(b, 0, proposed, proposed_len) != 0) return free(data), -1;
  history_free_buffer(b);
  b->history = loaded;
  b->n_history = b->history_cap = b->undo_at = b->redo_end = n_loaded;
  if (n_loaded) b->history_group = loaded[n_loaded - 1].group;
  b->suggested_history_start = 0;
  b->dirty = false;
  b->suggested = true;
  b->comments_visible = true;

  for (int i = 0; i < n_comments; i++) {
    size_t text_len = 0;
    edit_comment * c = &b->comments[i];
    used = 0;
    if (sscanf(p, "comment %zu %zu %zu%*1[\n]%n", &c->start, &c->end,
               &text_len, &used) != 3 || used <= 0 || p + used > end ||
        text_len > (size_t) (end - (p + used))) return free(data), -1;
    p += used;
    c->text = malloc(text_len + 1);
    if (c->text == NULL) return free(data), -1;
    memcpy(c->text, p, text_len);
    c->text[text_len] = '\0';
    p += text_len;
    if (p >= end || *p++ != '\n') return free(data), -1;
    if (end - p >= 9 && memcmp(p, "selected ", 9) == 0) {
      size_t selected_len = 0;
      if (parse_size_line(&p, end, "selected %zu%*1[\n]%n", &selected_len) != 0 ||
          selected_len > (size_t) (end - p)) return free(data), -1;
      p += selected_len;
      if (p >= end || *p++ != '\n') return free(data), -1;
    }
    b->n_comments++;
  }
  track_rebuild(b);
  free(data);
  return 2;
}

static int smart_match(const char * regex, const char * text, size_t len,
                       int * start, int * end) {
  size_t n = strlen(regex);
  match(regex, text, start, end);
  if (*start >= 0) return 1;
  if (*end >= 0) return 0;

  if (n == 0 || n > len) return 0;
  for (size_t i = 0; i + n <= len; i++) {
    if (memcmp(text + i, regex, n) == 0) {
      *start = (int) i;
      *end = (int) (i + n);
      return 1;
    }
  }
  return 0;
}

static int buffer_search_range(buffer * b, size_t from, size_t len, const char * regex,
                               size_t * start, size_t * end) {
  if (from > len) from = len;
  char * text = malloc(len - from + 1);
  if (text == NULL) return -1;
  for (size_t i = from; i < len; i++) text[i - from] = buffer_at(b, i);
  text[len - from] = '\0';

  int a = -1;
  int z = -1;
  int rc = smart_match(regex, text, len - from, &a, &z);
  free(text);
  if (rc != 1) return rc;
  *start = from + (size_t) a;
  *end = from + (size_t) z;
  return 1;
}

static int buffer_search(buffer * b, size_t from, const char * regex,
                         size_t * start, size_t * end) {
  return buffer_search_range(b, from, buffer_len(b), regex, start, end);
}

static int buffer_search_back(buffer * b, size_t from, const char * regex,
                              size_t * start, size_t * end) {
  size_t len = buffer_len(b);
  size_t pos = 0;
  int found = 0;
  if (from > len) from = len;
  while (pos <= from) {
    size_t a = 0;
    size_t z = 0;
    int rc = buffer_search(b, pos, regex, &a, &z);
    if (rc != 1 || a > from) break;
    *start = a;
    *end = z;
    found = 1;
    pos = (z > pos) ? z : a + 1;
  }
  return found;
}

static size_t line_start(buffer * b, size_t pos) {
  if (b->render_text && pos >= b->render_start && pos <= b->render_end) {
    b->known_line_start = b->render_start;
    b->known_line_through = b->render_end;
    return b->render_start;
  }
  if (pos < b->known_line_start) {
    b->known_line_through = pos;
    while (pos > 0 && buffer_at(b, pos - 1) != '\n') pos--;
    b->known_line_start = pos;
  } else if (pos > b->known_line_through) {
    for (size_t i = b->known_line_through; i < pos; i++)
      if (buffer_at(b, i) == '\n') b->known_line_start = i + 1;
    b->known_line_through = pos;
  }
  return b->known_line_start;
}

static size_t line_end(buffer * b, size_t pos) {
  size_t len = buffer_len(b);
  if (b->kind == BUFFER_FIND) pos = line_start(b, pos);
  while (pos < len && buffer_at(b, pos) != '\n' &&
         (b->kind != BUFFER_FIND || buffer_at(b, pos) != '\t')) pos++;
  return pos;
}

static size_t next_line(buffer * b, size_t pos) {
  if (b->render_text && pos >= b->render_start && pos <= b->render_end)
    return b->render_next;
  size_t len = buffer_len(b);
  while ((pos < len) && (buffer_at(b, pos) != '\n')) pos++;
  return (pos < len) ? pos + 1 : len;
}

static size_t prev_line(buffer * b, size_t pos) {
  pos = line_start(b, pos);
  return (pos == 0) ? 0 : line_start(b, pos - 1);
}

static size_t tab_stop(edit_state * e, size_t col) {
  return (size_t) e->tab_width - (col % (size_t) e->tab_width);
}

static bool utf8_cont(buffer * b, size_t pos) {
  return ((unsigned char) buffer_at(b, pos) & 0xc0) == 0x80;
}

static size_t utf8_len_at(buffer * b, size_t pos, size_t end) {
  unsigned char c = (unsigned char) buffer_at(b, pos);
  if (c < 0x80 || pos >= end) return 1;
  if (c >= 0xc2 && c <= 0xdf && pos + 1 < end && utf8_cont(b, pos + 1)) return 2;
  if (pos + 2 < end && c == 0xe0 && (unsigned char) buffer_at(b, pos + 1) >= 0xa0 &&
      (unsigned char) buffer_at(b, pos + 1) <= 0xbf && utf8_cont(b, pos + 2)) return 3;
  if (pos + 2 < end && c >= 0xe1 && c <= 0xec && utf8_cont(b, pos + 1) &&
      utf8_cont(b, pos + 2)) return 3;
  if (pos + 2 < end && c == 0xed && (unsigned char) buffer_at(b, pos + 1) >= 0x80 &&
      (unsigned char) buffer_at(b, pos + 1) <= 0x9f && utf8_cont(b, pos + 2)) return 3;
  if (pos + 2 < end && c >= 0xee && c <= 0xef && utf8_cont(b, pos + 1) &&
      utf8_cont(b, pos + 2)) return 3;
  if (pos + 3 < end && c == 0xf0 && (unsigned char) buffer_at(b, pos + 1) >= 0x90 &&
      (unsigned char) buffer_at(b, pos + 1) <= 0xbf && utf8_cont(b, pos + 2) &&
      utf8_cont(b, pos + 3)) return 4;
  if (pos + 3 < end && c >= 0xf1 && c <= 0xf3 && utf8_cont(b, pos + 1) &&
      utf8_cont(b, pos + 2) && utf8_cont(b, pos + 3)) return 4;
  if (pos + 3 < end && c == 0xf4 && (unsigned char) buffer_at(b, pos + 1) >= 0x80 &&
      (unsigned char) buffer_at(b, pos + 1) <= 0x8f && utf8_cont(b, pos + 2) &&
      utf8_cont(b, pos + 3)) return 4;
  return 1;
}

static size_t utf8_next_pos(buffer * b, size_t pos) {
  size_t len = buffer_len(b);
  if (pos >= len) return len;
  return pos + utf8_len_at(b, pos, len);
}

size_t utf8_prev_pos(buffer * b, size_t pos) {
  size_t len = buffer_len(b);
  if (pos == 0) return 0;
  if (pos > len) pos = len;
  size_t start = pos - 1;
  while (start > 0 && utf8_cont(b, start) && pos - start < 4) start--;
  if (utf8_len_at(b, start, len) == pos - start) return start;
  return pos - 1;
}

static size_t char_width(edit_state * e, buffer * b, size_t pos, size_t col) {
  return (buffer_at(b, pos) == '\t') ? tab_stop(e, col) : 1;
}

static size_t visual_col(edit_state * e, buffer * b, size_t start, size_t pos) {
  if (b->columns_start != start || b->columns_tab != e->tab_width) {
    b->n_columns = 0;
    b->columns_start = start;
    b->columns_tab = e->tab_width;
  }
  size_t lo = 0, hi = b->n_columns;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (b->columns[mid].pos <= pos) lo = mid + 1;
    else hi = mid;
  }
  size_t col = 0;
  if (lo) start = b->columns[lo - 1].pos, col = b->columns[lo - 1].col;
  size_t checkpoint = start;
  while (start < pos && start < buffer_len(b) && buffer_at(b, start) != '\n') {
    col += char_width(e, b, start, col);
    start = utf8_next_pos(b, start);
    if (start - checkpoint < 256 || (b->n_columns && start <= b->columns[b->n_columns - 1].pos))
      continue;
    if (b->n_columns == b->columns_cap) {
      size_t cap = b->columns_cap ? b->columns_cap * 2 : 32;
      column_point * points = realloc(b->columns, cap * sizeof(*points));
      if (!points) continue;
      b->columns = points;
      b->columns_cap = cap;
    }
    b->columns[b->n_columns++] = (column_point){start, col};
    checkpoint = start;
  }
  return col;
}

static size_t visual_column_pos(edit_state * e, buffer * b,
                                size_t start, size_t preferred) {
  size_t end = buffer_len(b);
  size_t col = 0;
  if (b->columns_start == start && b->columns_tab == e->tab_width) {
    size_t lo = 0, hi = b->n_columns;
    while (lo < hi) {
      size_t mid = lo + (hi - lo) / 2;
      if (b->columns[mid].col <= preferred) lo = mid + 1;
      else hi = mid;
    }
    if (lo) start = b->columns[lo - 1].pos, col = b->columns[lo - 1].col;
  }
  size_t pos = start;
  for (; pos < end && buffer_at(b, pos) != '\n'; pos = utf8_next_pos(b, pos)) {
    size_t next = col + char_width(e, b, pos, col);
    if (preferred < next) return pos;
    col = next;
  }
  return pos;
}

static size_t line_col_pos(buffer * b, size_t line, size_t col) {
  size_t pos = 0;
  if (line == 0 || col == 0) return SIZE_MAX;

  for (size_t l = 1; l < line; l++) {
    size_t n = next_line(b, pos);
    if (n == pos) return SIZE_MAX;
    pos = n;
  }
  for (size_t c = 1; c < col && pos < buffer_len(b); c++) {
    if (buffer_at(b, pos) == '\n') break;
    pos++;
  }
  return pos;
}

static void pos_line_col(buffer * b, size_t pos, size_t * line, size_t * col) {
  if (pos > buffer_len(b)) pos = buffer_len(b);
  size_t i = b->counted_pos;
  *line = b->counted_line ? b->counted_line : 1;
  *col = b->counted_col ? b->counted_col : 1;
  for (; i < pos; i++) {
    if (buffer_at(b, i) == '\n') {
      (*line)++;
      *col = 1;
    } else {
      (*col)++;
    }
  }
  while (i > pos) {
    i--;
    if (buffer_at(b, i) == '\n') {
      (*line)--;
      *col = i - line_start(b, i) + 1;
    } else (*col)--;
  }
  b->counted_pos = pos;
  b->counted_line = *line;
  b->counted_col = *col;
}

static int parse_point(const char * s, size_t * pos, buffer * b) {
  char * end = NULL;
  size_t line = (size_t) strtoull(s, &end, 10);
  if (end == s || *end != ':') return -1;
  size_t col = (size_t) strtoull(end + 1, &end, 10);
  if (*end != '\0') return -1;
  *pos = line_col_pos(b, line, col);
  return (*pos == SIZE_MAX) ? -1 : 0;
}

static int parse_range(const char * s, size_t * start, size_t * end, buffer * b) {
  char copy[128];
  if (snprintf(copy, sizeof(copy), "%s", s) >= (int) sizeof(copy)) return -1;
  char * split = strstr(copy, "..");
  if (split == NULL) return -1;
  *split = '\0';
  return parse_point(copy, start, b) || parse_point(split + 2, end, b);
}

static char * read_stdin(size_t * n) {
  size_t cap = 4096;
  char * s = malloc(cap);
  if (s == NULL) return NULL;
  *n = 0;

  for (;;) {
    if (*n == cap) {
      cap *= 2;
      char * next = realloc(s, cap);
      if (next == NULL) {
        free(s);
        return NULL;
      }
      s = next;
    }
    size_t got = fread(s + *n, 1, cap - *n, stdin);
    *n += got;
    if (got == 0) break;
  }
  return s;
}

static void out_add(output * o, const char * s, size_t n) {
  if (o->len + n + 1 > o->cap) {
    size_t cap = (o->cap == 0) ? 4096 : o->cap * 2;
    while (cap < o->len + n + 1) cap *= 2;
    char * data = realloc(o->data, cap);
    if (data == NULL) return;
    o->data = data;
    o->cap = cap;
  }
  memcpy(o->data + o->len, s, n);
  o->len += n;
  o->data[o->len] = '\0';
}

static void out_s(output * o, const char * s) {
  out_add(o, s, strlen(s));
}

// Finish terminal frames even when resizing interrupts or shortens a write.
static void terminal_write(const char * text, size_t len) {
  while (len > 0) {
    ssize_t n = write(STDOUT_FILENO, text, len);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return;
    text += n;
    len -= (size_t) n;
  }
}

static void out_f(output * o, const char * fmt, ...) {
  char buf[128];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n <= 0) return;
  if ((size_t) n < sizeof(buf)) {
    out_add(o, buf, (size_t) n);
    return;
  }
  // Format long output without truncation or reading beyond the stack buffer.
  char * text = malloc((size_t) n + 1);
  if (text == NULL) return;
  va_start(ap, fmt);
  vsnprintf(text, (size_t) n + 1, fmt, ap);
  va_end(ap);
  out_add(o, text, (size_t) n);
  free(text);
}

static long long now_ms(void);

// Mark abbreviated messages and stop before an incomplete UTF-8 character.
static void format_message(char * text, size_t size, const char * fmt, va_list ap) {
  int n = vsnprintf(text, size, fmt, ap);
  if (n < (int) size) return;
  size_t end = size - 4;
  while (end > 0 && ((unsigned char) text[end] & 0xc0) == 0x80) end--;
  memcpy(text + end, "...", 4);
}

void set_status(edit_state * e, const char * fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  format_message(e->status, sizeof(e->status), fmt, ap);
  va_end(ap);
  e->status_ms = now_ms();
}

static bool status_busy(edit_state * e) {
  return e->footer[0] || e->debug_note_prompt || e->find_prompt || e->switch_default >= 0 ||
    e->command_prompt || e->run_prompt || e->input_prompt || e->search_prompt ||
    e->replace_phase || e->prefix;
}

static int status_timeout(edit_state * e) {
  if (status_busy(e) || strcmp(e->status, DEFAULT_STATUS) == 0) return -1;
  long long left = e->status_ms + STATUS_TIMEOUT_MS - now_ms();
  return (left > 0) ? (int) left : 0;
}

static void status_expire(edit_state * e) {
  if (status_timeout(e) == 0) set_status(e, "%s", DEFAULT_STATUS);
}

static void set_footer(edit_state * e, const char * fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  format_message(e->footer, sizeof(e->footer), fmt, ap);
  va_end(ap);
}

static long long now_ms(void) {
  struct timeval tv;
  gettimeofday(&tv, NULL);
  return (long long) tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static void out_hex(output * o, const unsigned char * s, size_t n) {
  for (size_t i = 0; i < n; i++) out_f(o, "%02x%s", s[i], (i + 1 == n) ? "" : " ");
}

static void key_text(int key, char * out, size_t n) {
  if (key == KEY_ESC) snprintf(out, n, "ESC");
  else if (key == KEY_ENTER) snprintf(out, n, "ENTER");
  else if (key == KEY_BACKTAB) snprintf(out, n, "Shift-Tab");
  else if (key == KEY_BACKSPACE) snprintf(out, n, "BACKSPACE");
  else if (key == KEY_UP) snprintf(out, n, "UP");
  else if (key == KEY_DOWN) snprintf(out, n, "DOWN");
  else if (key == KEY_LEFT) snprintf(out, n, "LEFT");
  else if (key == KEY_RIGHT) snprintf(out, n, "RIGHT");
  else if (key == KEY_PASTE_START) snprintf(out, n, "PASTE-START");
  else if (key == KEY_PASTE_END) snprintf(out, n, "PASTE-END");
  else if (key == KEY_MOUSE) snprintf(out, n, "MOUSE");
  else if (key >= KEY_META(0) && key < KEY_META(128)) {
    int c = key - KEY_META(0);
    snprintf(out, n, (c >= 32 && c < 127) ? "M-%c" : "M-%d", c);
  } else if (key == KEY_CTRL('_')) snprintf(out, n, "C-/");
  else if (key > 0 && key < 32) snprintf(out, n, "C-%c", key + 96);
  else if (key >= 32 && key < 127) snprintf(out, n, "%c", key);
  else snprintf(out, n, "%d", key);
}

static void out_clip(output * o, const char * s, size_t * used, size_t limit) {
  for (size_t i = 0; s[i] != '\0' && *used < limit; (*used)++) {
    size_t end = i + 1;
    while (((unsigned char) s[end] & 0xc0) == 0x80) end++;
    out_add(o, s + i, end - i);
    i = end;
  }
}

static void clipboard_write(const char * data, size_t len) {
  FILE * f = popen("pbcopy 2>/dev/null", "w");
  if (f == NULL) return;
  fwrite(data, 1, len, f);
  pclose(f);
}

static bool clipboard_read(output * o) {
  FILE * f = popen("pbpaste 2>/dev/null", "r");
  if (f == NULL) return false;
  char buf[1024];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out_add(o, buf, n);
  pclose(f);
  return o->len > 0;
}

static buffer * active_buffer(edit_state * e) {
  return &e->buffers[e->panes[e->active_pane].buffer];
}

static pane * active_pane(edit_state * e) {
  return &e->panes[e->active_pane];
}

static buffer * pane_buffer(edit_state * e, pane * p) {
  return &e->buffers[p->buffer];
}

static void clear_mark(edit_state * e) {
  active_pane(e)->mark_active = false;
  active_pane(e)->mouse_mark = false;
}

static void clear_prompt_mark(edit_state * e) {
  e->prompt_mark_text = NULL;
  e->prompt_mark = 0;
  e->prompt_mark_active = false;
}

static bool region_range(pane * p, size_t * start, size_t * end) {
  if (! p->mark_active || p->mark == p->cursor) return false;
  *start = p->mark < p->cursor ? p->mark : p->cursor;
  *end = p->mark < p->cursor ? p->cursor : p->mark;
  return true;
}

static void action_other(edit_state * e) {
  e->last_action = ACTION_OTHER;
  e->yank_index = -1;
  e->yank_start = 0;
  e->yank_len = 0;
}

static void kill_ring_free(edit_state * e) {
  for (int i = 0; i < KILL_RING_MAX; i++) free(e->kill_ring[i].data);
}

static int kill_ring_prev(int i) {
  return (i + KILL_RING_MAX - 1) % KILL_RING_MAX;
}

static output * kill_entry(edit_state * e, bool append) {
  if (append && e->n_kills > 0) return &e->kill_ring[e->kill_head];
  e->kill_head = e->n_kills ? (e->kill_head + 1) % KILL_RING_MAX : 0;
  if (e->n_kills < KILL_RING_MAX) e->n_kills++;
  e->kill_ring[e->kill_head].len = 0;
  return &e->kill_ring[e->kill_head];
}

static bool kill_push_text(edit_state * e, const char * data, size_t len) {
  if (len == 0) return false;
  output * k = kill_entry(e, e->last_action == ACTION_KILL);
  out_add(k, data, len);
  clipboard_write(k->data, k->len);
  e->last_action = ACTION_KILL;
  return true;
}

bool kill_push(edit_state * e, buffer * b, size_t start, size_t end) {
  if (end <= start) return false;
  output o = {0};
  for (size_t i = start; i < end; i++) out_add(&o, &(char){buffer_at(b, i)}, 1);
  bool ok = kill_push_text(e, o.data, o.len);
  free(o.data);
  return ok;
}

static void history_free_one(history * h) {
  free(h->text);
  memset(h, 0, sizeof(*h));
}

static void buffer_refresh_dirty(buffer * b) {
  b->dirty = b->undo_at != b->clean_at;
}

static void history_truncate(buffer * b) {
  if (b->undo_at >= b->n_history) return;
  for (int i = b->undo_at; i < b->n_history; i++) history_free_one(&b->history[i]);
  if (b->clean_at > b->undo_at) b->clean_at = -1;
  b->n_history = b->undo_at;
  b->redo_end = b->undo_at;
}

static int history_grow(buffer * b) {
  if (b->n_history < b->history_cap) return 0;
  int cap = b->history_cap ? b->history_cap * 2 : HISTORY_INITIAL;
  history * h = realloc(b->history, (size_t) cap * sizeof(history));
  if (h == NULL) return -1;
  b->history = h;
  b->history_cap = cap;
  return 0;
}

static int history_add(buffer * b, int kind, size_t pos,
                       const char * text, size_t len, unsigned group) {
  if (history_grow(b) != 0) return -1;
  history * h = &b->history[b->n_history];
  h->text = malloc(len ? len : 1);
  if (h->text == NULL) return -1;
  if (len) memcpy(h->text, text, len);
  h->kind = kind;
  h->pos = pos;
  h->len = len;
  h->group = group;
  b->n_history++;
  return 0;
}

static int track_grow(buffer * b, int need) {
  if (b->n_atoms + need <= b->atoms_cap) return 0;
  int cap = b->atoms_cap ? b->atoms_cap * 2 : 16;
  while (cap < b->n_atoms + need) cap *= 2;
  track_atom * atoms = realloc(b->atoms, (size_t) cap * sizeof(track_atom));
  if (atoms == NULL) return -1;
  b->atoms = atoms;
  b->atoms_cap = cap;
  return 0;
}

static int track_add(buffer * b, int at, int kind, const char * text, size_t len) {
  if (len == 0) return 0;
  if (track_grow(b, 1) != 0) return -1;
  memmove(&b->atoms[at + 1], &b->atoms[at],
          (size_t) (b->n_atoms - at) * sizeof(track_atom));
  b->atoms[at].text = malloc(len);
  if (b->atoms[at].text == NULL) return -1;
  memcpy(b->atoms[at].text, text, len);
  b->atoms[at].kind = kind;
  b->atoms[at].len = len;
  b->n_atoms++;
  return 0;
}

static int track_split(buffer * b, int i, size_t at) {
  track_atom * a = &b->atoms[i];
  if (at == 0 || at >= a->len) return 0;
  size_t tail = a->len - at;
  if (track_add(b, i + 1, a->kind, a->text + at, tail) != 0) return -1;
  b->atoms[i].len = at;
  return 0;
}

static int track_boundary(buffer * b, size_t pos) {
  size_t visible = 0;
  for (int i = 0; i < b->n_atoms; i++) {
    track_atom * a = &b->atoms[i];
    if (a->kind == TRACK_DELETE) continue;
    if (visible + a->len > pos) {
      size_t at = pos - visible;
      if (at > 0 && track_split(b, i, at) == 0) return i + 1;
      return i;
    }
    visible += a->len;
  }
  return b->n_atoms;
}

static void track_remove(buffer * b, int i) {
  free(b->atoms[i].text);
  memmove(&b->atoms[i], &b->atoms[i + 1],
          (size_t) (b->n_atoms - i - 1) * sizeof(track_atom));
  b->n_atoms--;
}

static void track_merge(buffer * b) {
  for (int i = 1; i < b->n_atoms;) {
    track_atom * a = &b->atoms[i - 1];
    track_atom * z = &b->atoms[i];
    if (a->kind != z->kind) {
      i++;
      continue;
    }
    char * text = realloc(a->text, a->len + z->len);
    if (text == NULL) return;
    memcpy(text + a->len, z->text, z->len);
    a->text = text;
    a->len += z->len;
    track_remove(b, i);
  }
}

static void track_insert(buffer * b, size_t pos, const char * text, size_t len) {
  int at = track_boundary(b, pos);
  track_add(b, at, TRACK_INSERT, text, len);
  track_merge(b);
}

static void track_delete(buffer * b, size_t pos, size_t len) {
  while (len > 0) {
    int i = track_boundary(b, pos);
    while (i < b->n_atoms && b->atoms[i].kind == TRACK_DELETE) i++;
    if (i >= b->n_atoms) break;
    track_atom * a = &b->atoms[i];
    size_t n = a->len < len ? a->len : len;
    track_split(b, i, n);
    if (b->atoms[i].kind == TRACK_INSERT) track_remove(b, i);
    else b->atoms[i].kind = TRACK_DELETE;
    len -= n;
  }
  track_merge(b);
}

static void track_rebuild(buffer * b) {
  b->review_version++;
  track_clear(b);
  if (! b->suggested || b->base == NULL) return;
  track_add(b, 0, TRACK_SAME, b->base, b->base_len);
  int end = b->undo_at < b->n_history ? b->undo_at : b->n_history;
  for (int i = b->suggested_history_start; i < end; i++) {
    history * h = &b->history[i];
    if (h->kind == HIST_INSERT) track_insert(b, h->pos, h->text, h->len);
    else track_delete(b, h->pos, h->len);
  }
}

static int edit_insert_raw(edit_state * e, size_t pos, const char * text, size_t len) {
  if (len == 0) return 0;
  int bnum = active_pane(e)->buffer;
  buffer * b = active_buffer(e);
  if (buffer_insert(b, pos, text, len) != 0) return -1;
  if (b->suggested) for (int i = 0; i < b->n_comments; i++) {
    if (b->comments[i].start >= pos) b->comments[i].start += len;
    if (b->comments[i].end >= pos) b->comments[i].end += len;
  }
  for (int i = 0; i < e->n_panes; i++) {
    if (e->panes[i].buffer != bnum) continue;
    e->panes[i].wrap_end = 0;
    if (e->panes[i].mark_active && e->panes[i].mark >= pos) e->panes[i].mark += len;
    if (i == e->active_pane) continue;
    if (e->panes[i].cursor >= pos) e->panes[i].cursor += len;
    if (e->panes[i].top > pos) e->panes[i].top += len;
  }
  return 0;
}

static int edit_insert(edit_state * e, size_t pos, const char * text,
                       size_t len, unsigned group, bool reset_undo) {
  if (len == 0) return 0;
  buffer * b = active_buffer(e);
#ifdef EDIT_COMPLETION
  if (b->chat && (pos < b->chat_start || chat_busy(b->chat))) {
    set_status(e, "transcript is read only"); return -1;
  }
#endif
  if (reset_undo) history_truncate(b);
  if (edit_insert_raw(e, pos, text, len) != 0) return -1;
  if (history_add(b, HIST_INSERT, pos, text, len, group) != 0) return -1;
  if (reset_undo) b->undo_at = b->n_history;
  if (reset_undo) b->redo_end = b->undo_at;
  if (reset_undo) buffer_refresh_dirty(b);
  if (reset_undo) track_rebuild(b);
  return 0;
}

static int edit_delete_raw(edit_state * e, size_t start, size_t end) {
  buffer * b = active_buffer(e);
  size_t len = buffer_len(b);
  if (start > len) start = len;
  if (end > len) end = len;
  if (end <= start) return 0;

  int bnum = active_pane(e)->buffer;
  size_t n = end - start;
  buffer_delete(b, start, end);
  if (b->suggested) for (int i = 0; i < b->n_comments; i++) {
    edit_comment * c = &b->comments[i];
    c->start = c->start <= start ? c->start : c->start >= end ? c->start - n : start;
    c->end = c->end <= start ? c->end : c->end >= end ? c->end - n : start;
    if (c->end < c->start) c->end = c->start;
  }
  for (int i = 0; i < e->n_panes; i++) {
    pane * p = &e->panes[i];
    if (p->buffer != bnum) continue;
    p->wrap_end = 0;
    if (p->mark_active && p->mark > start)
      p->mark = (p->mark >= end) ? p->mark - n : start;
    if (i == e->active_pane) continue;
    if (p->cursor > start) p->cursor = (p->cursor >= end) ? p->cursor - n : start;
    if (p->top > start) p->top = (p->top >= end) ? p->top - n : start;
  }
  return 0;
}

static int edit_delete(edit_state * e, size_t start, size_t end,
                       unsigned group, bool reset_undo) {
  buffer * b = active_buffer(e);
  size_t len = buffer_len(b);
  if (start > len) start = len;
  if (end > len) end = len;
  if (end <= start) return 0;

#ifdef EDIT_COMPLETION
  if (b->chat && (start < b->chat_start || chat_busy(b->chat))) {
    set_status(e, "transcript is read only"); return -1;
  }
#endif
  if (reset_undo) history_truncate(b);
  size_t n = end - start;
  char * text = malloc(n);
  if (text == NULL) return -1;
  for (size_t i = 0; i < n; i++) text[i] = buffer_at(b, start + i);
  if (edit_delete_raw(e, start, end) != 0) {
    free(text);
    return -1;
  }
  int rc = history_add(b, HIST_DELETE, start, text, n, group);
  free(text);
  if (rc != 0) return -1;
  if (reset_undo) b->undo_at = b->n_history;
  if (reset_undo) b->redo_end = b->undo_at;
  if (reset_undo) buffer_refresh_dirty(b);
  if (reset_undo) track_rebuild(b);
  return 0;
}

static int path_absolute(const char * path, char * out, size_t n) {
  if (path[0] == '~' && (path[1] == '\0' || path[1] == '/')) {
    const char * home = getenv("HOME");
    if (home == NULL || home[0] == '\0') return -1;
    return snprintf(out, n, "%s%s", home, path + 1) < (int) n ? 0 : -1;
  }
  if (path[0] == '/') return snprintf(out, n, "%s", path) < (int) n ? 0 : -1;
  char cwd[PATH_SIZE];
  if (getcwd(cwd, sizeof(cwd)) == NULL) return -1;
  return snprintf(out, n, "%s/%s", cwd, path) < (int) n ? 0 : -1;
}

static void chomp(char * s) {
  s[strcspn(s, "\r\n")] = '\0';
}

static int recent_save(const char * path);
static int selected_buffer(edit_state * e);
static pane_rect pane_area(edit_state * e, int i);
static int split_pane(edit_state * e, int layout);
static int cmd_close_pane(edit_state * e, int key);
static int cmd_insert(edit_state * e, int key);
static void refresh_buffer_list(edit_state * e);
static bool prompt_footer_cursor(edit_state * e);
static bool prompt_region_range(edit_state * e, prompt_slot * s,
                                size_t * start, size_t * end);
static const char * file_name(const char * path);
static void track_rebuild(buffer * b);

static int save_modified_file(edit_state * e, buffer * b) {
  if (b->kind == BUFFER_FILE && b->dirty && buffer_save(b) != 0)
    return set_status(e, "save failed"), -1;
  return 0;
}

static int buffer_set_text(buffer * b, const char * name, int kind, const char * text) {
  bool marked = b->kill_mark;
  buffer_free(b);
  if (buffer_blank_kind(b, name, kind) != 0) return -1;
  b->kill_mark = marked;
  if (buffer_insert(b, 0, text, strlen(text)) != 0) return -1;
  b->dirty = false;
  return 0;
}

static bool read_only_buffer(buffer * b) {
  return b->read_only || b->kind == BUFFER_SPELL || b->kind == BUFFER_LIST || b->kind == BUFFER_HELP ||
    b->kind == BUFFER_RUN || b->kind == BUFFER_REVIEW;
}

static void save_pane_state(edit_state * e) {
  pane * p = active_pane(e);
  buffer * b = pane_buffer(e, p);
  if (b->kind == BUFFER_LIST) return;
  b->cursor = p->cursor;
  b->top = p->wrap ? line_start(b, p->top) : p->top;
}

static int list_buffer(edit_state * e) {
  for (int i = 0; i < e->n_buffers; i++)
    if (e->buffers[i].kind == BUFFER_LIST) return i;
  return -1;
}

static int review_buffer(edit_state *e) {
  for (int i = 0; i < e->n_buffers; i++)
    if (e->buffers[i].kind == BUFFER_REVIEW) return i;
  return -1;
}

// Pair the selectable review with its source independently of showing a pane.
static int prepare_review(edit_state *e, int id, int source) {
  if (id < 0) {
    id = e->n_buffers;
    if (!reserve_buffer_slot(e, id) ||
        buffer_blank_kind(&e->buffers[id], "*Suggested Changes*", BUFFER_REVIEW)) return -1;
    e->buffers[id].review_source = -1;
    e->n_buffers++;
  }
  buffer *b = &e->buffers[id];
  if (b->review_source != source) {
    b->review_source = source;
    b->review_selected = -1;
  }
  return id;
}

static int find_buffer(edit_state * e) {
  for (int i = 0; i < e->n_buffers; i++)
    if (e->buffers[i].kind == BUFFER_FIND) return i;
  return -1;
}

static int help_buffer(edit_state * e) {
  for (int i = 0; i < e->n_buffers; i++)
    if (e->buffers[i].kind == BUFFER_HELP) return i;
  return -1;
}

static int run_buffer(edit_state * e) {
  for (int i = 0; i < e->n_buffers; i++)
    if (e->buffers[i].kind == BUFFER_RUN) return i;
  return -1;
}

static int path_buffer(edit_state * e, const char * path) {
  for (int i = 0; i < e->n_buffers; i++)
    if (e->buffers[i].kind == BUFFER_FILE && strcmp(e->buffers[i].path, path) == 0)
      return i;
  return -1;
}

static int next_real_buffer(edit_state * e, int from) {
  for (int step = 1; step <= e->n_buffers; step++) {
    int i = (from + step) % e->n_buffers;
    if (e->buffers[i].kind != BUFFER_LIST) return i;
  }
  return -1;
}

static bool buffer_visible_elsewhere(edit_state * e, int buffer) {
  for (int i = 0; i < e->n_panes; i++)
    if (i != e->active_pane && e->panes[i].buffer == buffer) return true;
  return false;
}

static int next_hidden_buffer(edit_state * e, int from) {
  for (int step = 1; step < e->n_buffers; step++) {
    int i = (from + step) % e->n_buffers;
    if (e->buffers[i].kind != BUFFER_LIST && ! buffer_visible_elsewhere(e, i))
      return i;
  }
  return -1;
}

static int previous_real_buffer(edit_state * e, int from) {
  for (int step = 1; step <= e->n_buffers; step++) {
    int i = (from - step + e->n_buffers) % e->n_buffers;
    if (e->buffers[i].kind != BUFFER_LIST) return i;
  }
  return -1;
}

static bool buffer_changed(buffer * b) {
  struct stat st;
  if (b->kind != BUFFER_FILE || b->dirty) return false;
  if (stat(b->path, &st) != 0) return false;
  return st.st_size != b->disk_size || st.st_mtime != b->disk_mtime;
}

static int reload_buffer(buffer * b) {
  char path[PATH_SIZE];
  size_t cursor = b->cursor;
  size_t top = b->top;
  bool read_only = b->read_only, marked = b->kill_mark;
  if (snprintf(path, sizeof(path), "%s", b->path) >= (int) sizeof(path)) return -1;
  buffer_free(b);
  if (buffer_load(b, path) != 0) return -1;
  size_t len = buffer_len(b);
  b->cursor = cursor < len ? cursor : len;
  b->top = top < len ? top : len;
  b->read_only = read_only;
  b->kill_mark = marked;
  return 0;
}

static int ensure_scratch(edit_state * e) {
  for (int i = 0; i < e->n_buffers; i++)
    if (e->buffers[i].kind == BUFFER_SCRATCH) return i;
  if (!reserve_buffer_slot(e, e->n_buffers)) return -1;
  return buffer_scratch(&e->buffers[e->n_buffers]) == 0 ? e->n_buffers++ : -1;
}

// A failed autosave leaves the outgoing buffer dirty and available to revisit.
static const char *navigation_save(edit_state *e) {
  buffer *b = active_buffer(e);
#ifdef EDIT_COMPLETION
  if (b->chat && chat_busy(b->chat)) return "";
#endif
  return save_modified_file(e, b) ? " (previous buffer still unsaved)" : "";
}

static void leave_pane_buffer(edit_state *e) {
  buffer *b = active_buffer(e);
  save_pane_state(e);
  if (b->kind == BUFFER_REVIEW && b->review_source >= 0 &&
      !buffer_visible_elsewhere(e, active_pane(e)->buffer))
    e->buffers[b->review_source].comments_visible = false;
}

static int switch_to_buffer(edit_state * e, int i) {
  if (i < 0 || i >= e->n_buffers) return set_status(e, "no buffer"), 0;
  const char *unsaved = navigation_save(e);
  if (buffer_changed(&e->buffers[i]) && reload_buffer(&e->buffers[i]) != 0)
    return set_status(e, "open failed"), 0;
  if (e->buffers[i].kind == BUFFER_REVIEW) {
    int origin = active_buffer(e)->kind == BUFFER_LIST ? active_pane(e)->return_buffer : active_pane(e)->buffer;
    int owner = e->buffers[i].review_source;
    if (origin >= 0 && origin < e->n_buffers && e->buffers[origin].suggested) owner = origin;
    if (owner < 0 || !e->buffers[owner].suggested) {
      for (owner = 0; owner < e->n_buffers && !e->buffers[owner].suggested; owner++) {}
      if (owner == e->n_buffers) return set_status(e, "no active suggested changes"), 0;
    }
    prepare_review(e, i, owner);
    e->buffers[owner].comments_visible = true;
  }
  if (active_pane(e)->buffer != i) leave_pane_buffer(e);
  if (e->buffers[i].kind == BUFFER_HELP && active_buffer(e)->kind != BUFFER_HELP && active_buffer(e)->kind != BUFFER_LIST)
    active_pane(e)->return_buffer = active_pane(e)->buffer;
  if (active_buffer(e)->kind == BUFFER_LIST || active_buffer(e)->chat)
    active_pane(e)->wrap = default_wrap(e->buffers[i].path);
  active_pane(e)->buffer = i;
  active_pane(e)->cursor = e->buffers[i].cursor;
  if (e->buffers[i].chat) active_pane(e)->wrap = 2;
  if (e->buffers[i].kind == BUFFER_REVIEW) active_pane(e)->wrap = 1;
  active_pane(e)->top = e->buffers[i].top;
  active_pane(e)->left_col = 0;
  active_pane(e)->preferred_col = SIZE_MAX;
  active_pane(e)->mark_active = false;
  if (e->buffers[i].kind == BUFFER_FILE) recent_save(e->buffers[i].path);
  refresh_buffer_list(e);
  set_status(e, "opened %s%s", file_name(e->buffers[i].path), unsaved);
  return 0;
}

static int switch_to_path(edit_state * e, const char * path) {
  int i = path_buffer(e, path);
  if (i >= 0) return switch_to_buffer(e, i);
  if (!reserve_buffer_slot(e, e->n_buffers)) return set_status(e, "cannot allocate buffer"), 0;
  const char *unsaved = navigation_save(e);
  bool exists = access(path, F_OK) == 0;
  if (buffer_load(&e->buffers[e->n_buffers], path) != 0)
    return set_status(e, "open failed"), 0;
  i = e->n_buffers++;
  int resumed = buffer_resume_edits(&e->buffers[i]);
  leave_pane_buffer(e);
  active_pane(e)->buffer = i;
  active_pane(e)->wrap = e->buffers[i].chat ? 2 : default_wrap(path);
  active_pane(e)->cursor = e->buffers[i].cursor;
  active_pane(e)->top = 0;
  active_pane(e)->left_col = 0;
  active_pane(e)->preferred_col = SIZE_MAX;
  active_pane(e)->mark_active = false;
  recent_save(path);
  refresh_buffer_list(e);
  if (resumed == 1) set_status(e, "edits conflict: source changed");
  else if (resumed == 2) set_status(e, "resumed suggested changes");
  else set_status(e, "%s %s%s", exists ? "opened" : "new file", file_name(path), unsaved);
  return 0;
}

static void clamp_panes(edit_state * e, int bnum) {
  size_t len = buffer_len(&e->buffers[bnum]);
  for (int i = 0; i < e->n_panes; i++) {
    if (e->panes[i].buffer != bnum) continue;
    if (e->panes[i].cursor > len) e->panes[i].cursor = len;
    if (e->panes[i].top > len) e->panes[i].top = len;
    if (e->panes[i].mark > len) e->panes[i].mark = len;
    e->panes[i].wrap_end = 0;
    e->panes[i].preferred_col = SIZE_MAX;
  }
}

static void auto_reload(edit_state * e) {
  bool changed = false;
  save_pane_state(e);
  for (int i = 0; i < e->n_buffers; i++) {
    if (! buffer_changed(&e->buffers[i])) continue;
    if (reload_buffer(&e->buffers[i]) == 0) {
      clamp_panes(e, i);
      changed = true;
      set_status(e, "reloaded %s", file_name(e->buffers[i].path));
    } else set_status(e, "reload failed");
  }
  if (changed) refresh_buffer_list(e);
}

static void refresh_buffer_list(edit_state * e) {
  int list = list_buffer(e);
  if (list < 0) return;
  output o = {0};
  for (int i = 0; i < e->n_buffers; i++)
    if (e->buffers[i].kind != BUFFER_LIST)
      out_f(&o, "%c %s\n", e->buffers[i].kill_mark ? 'D' : i == active_pane(e)->buffer ? '*' : ' ', e->buffers[i].path);
  buffer_set_text(&e->buffers[list], "*buffers*", BUFFER_LIST, o.data ? o.data : "");
  free(o.data);
  clamp_panes(e, list);
}

static int edit_home_path(char * out, size_t n, const char * name, bool create) {
  const char * home = getenv("HOME");
  if (home == NULL || home[0] == '\0') return -1;
  if (snprintf(out, n, "%s/.edit", home) >= (int) n) return -1;
  if (create) mkdir(out, 0755);
  return snprintf(out, n, "%s/.edit/%s", home, name) < (int) n ? 0 : -1;
}

static int recent_path(char * out, size_t n, bool create) {
  const char * override = getenv("EDIT_RECENT");
  if (override != NULL && override[0] != '\0')
    return snprintf(out, n, "%s", override) < (int) n ? 0 : -1;
  return edit_home_path(out, n, "recent", create);
}

static int config_path(char * out, size_t n, bool create) {
  return edit_home_path(out, n, "config", create);
}

// A versioned, atomic snapshot stores owned data; render caches and live tools restart.
static int session_path(char * path, size_t n, bool create) {
  const char * override = getenv("EDIT_SESSION");
  if (override) return *override ? (snprintf(path, n, "%s", override) < (int)n ? 0 : -1) : -1;
  return edit_home_path(path, n, "session", create);
}

static bool session_enabled(void) {
  const char * override = getenv("EDIT_SESSION");
  if (override && !*override) return false;
  char path[PATH_SIZE];
  return edit_home_path(path, sizeof(path), "session-disabled", false) == 0 && access(path, F_OK) != 0;
}

static int session_bytes(FILE * f, bool writing, void * data, size_t n) {
  return (writing ? fwrite(data, 1, n, f) : fread(data, 1, n, f)) == n ? 0 : -1;
}

static int session_blob(FILE * f, bool writing, char ** data, size_t * n) {
  if (session_bytes(f, writing, n, sizeof(*n))) return -1;
  if (!writing) {
    struct stat st;
    long pos = ftell(f);
    if (pos < 0 || fstat(fileno(f), &st) || *n > (size_t)(st.st_size - pos) || *n == SIZE_MAX) return -1;
    *data = calloc(*n + 1, 1);
    if (!*data) return -1;
  }
  return session_bytes(f, writing, *data, *n);
}

static bool session_count(FILE * f, int n, size_t minimum) {
  struct stat st;
  long pos = ftell(f);
  return n >= 0 && pos >= 0 && !fstat(fileno(f), &st) &&
    (size_t)n <= (size_t)(st.st_size - pos) / minimum;
}

#define SESSION_FIELD(v) do { if (session_bytes(f, writing, &(v), sizeof(v))) return -1; } while (0)
static int session_buffer(FILE * f, bool writing, buffer * b) {
  size_t n = writing ? strlen(b->path) : 0;
  if (session_blob(f, writing, &b->path, &n)) return -1;
  if (!n || strlen(b->path) != n) return -1;
  n = writing ? buffer_len(b) : 0;
  char * text = writing ? buffer_text(b, &n) : NULL;
  if (writing && !text) return -1;
#ifdef EDIT_COMPLETION
  if (writing && b->chat) { free(text); text = chat_archive(b, &n); if (!text) return -1; }
#endif
  int rc = session_blob(f, writing, &text, &n);
  if (!writing && !rc) {
    b->cap = n; b->gap_a = n; b->gap_b = n; b->data = text;
  } else free(text);
  if (rc) return -1;
#ifdef EDIT_COMPLETION
  if (!writing && chat_decode(b)) return -1;
#endif
  SESSION_FIELD(b->cursor); SESSION_FIELD(b->top);
  SESSION_FIELD(b->disk_size); SESSION_FIELD(b->disk_mtime);
  SESSION_FIELD(b->dirty); SESSION_FIELD(b->read_only); SESSION_FIELD(b->kind);
  if (b->kind < BUFFER_FILE || b->kind > BUFFER_SPELL ||
      b->cursor > buffer_len(b) || b->top > buffer_len(b)) return -1;
  if (!writing && b->kind == BUFFER_RUN) {
    const char * separator = strstr(b->data, "\n\n");
    if (separator) b->run_header_end = (size_t)(separator - b->data) + 2;
  }
  SESSION_FIELD(b->highlighting_off); SESSION_FIELD(b->spelling_off);
  SESSION_FIELD(b->find_group_columns); SESSION_FIELD(b->find_dir_width); SESSION_FIELD(b->find_file_width);
  SESSION_FIELD(b->undo_at); SESSION_FIELD(b->redo_end); SESSION_FIELD(b->clean_at);
  SESSION_FIELD(b->history_group); SESSION_FIELD(b->suggested_history_start);
  int count = b->n_history;
  SESSION_FIELD(count);
  if (count < 0 || count > INT_MAX / (int)sizeof(history) || b->undo_at < 0 ||
      b->undo_at > count || b->redo_end < b->undo_at || b->redo_end > count) return -1;
  if (!writing && !session_count(f, count, sizeof(size_t) * 2 + sizeof(int) + sizeof(unsigned))) return -1;
  if (!writing && count) {
    b->history = calloc((size_t)count, sizeof(history));
    if (!b->history) return -1;
    b->n_history = b->history_cap = count;
  }
  for (int i = 0; i < count; i++) {
    history * h = &b->history[i];
    SESSION_FIELD(h->kind); SESSION_FIELD(h->pos); SESSION_FIELD(h->group);
    if (session_blob(f, writing, &h->text, &h->len)) return -1;
    if (h->kind != HIST_INSERT && h->kind != HIST_DELETE) return -1;
  }
  SESSION_FIELD(b->suggested); SESSION_FIELD(b->comments_visible);
  if (session_blob(f, writing, &b->base, &b->base_len)) return -1;
  count = b->n_comments;
  SESSION_FIELD(count);
  if (count < 0 || count > COMMENT_MAX) return -1;
  if (!writing) b->n_comments = count;
  for (int i = 0; i < count; i++) {
    edit_comment * c = &b->comments[i];
    SESSION_FIELD(c->start); SESSION_FIELD(c->end);
    n = writing ? strlen(c->text) : 0;
    if (session_blob(f, writing, &c->text, &n)) return -1;
  }
  SESSION_FIELD(b->review_source); SESSION_FIELD(b->review_selected);
  if (b->kind == BUFFER_REVIEW && b->review_source < -1) return -1;
  count = b->n_review;
  SESSION_FIELD(count);
  if (count < 0 || count > INT_MAX / (int)sizeof(review_row)) return -1;
  if (!writing && !session_count(f, count, sizeof(size_t) * 4 + sizeof(int) * 2)) return -1;
  if (!writing && count) {
    b->review = calloc((size_t)count, sizeof(review_row));
    if (!b->review) return -1;
    b->n_review = count;
  }
  for (int i = 0; i < count; i++) {
    review_row * r = &b->review[i];
    SESSION_FIELD(r->style); SESSION_FIELD(r->anchor); SESSION_FIELD(r->end);
    SESSION_FIELD(r->offset); SESSION_FIELD(r->section);
    n = writing ? strlen(r->text) : 0;
    if (session_blob(f, writing, &r->text, &n)) return -1;
  }
  if (!writing) track_rebuild(b);
  return 0;
}

static int session_state(FILE * f, bool writing, edit_state * e, char * cwd) {
  char magic[16] = "EDIT-SESSION-1";
  SESSION_FIELD(magic);
  if (memcmp(magic, "EDIT-SESSION-1", 15)) return -1;
  if (session_bytes(f, writing, cwd, PATH_SIZE) || !memchr(cwd, 0, PATH_SIZE)) return -1;
  SESSION_FIELD(e->n_buffers); SESSION_FIELD(e->n_panes); SESSION_FIELD(e->n_layout_nodes);
  if (e->n_buffers < 1 || e->n_panes < 1 || e->n_panes > PANE_MAX ||
      e->n_layout_nodes < 1 || e->n_layout_nodes > LAYOUT_MAX) return -1;
  SESSION_FIELD(e->active_pane); SESSION_FIELD(e->layout); SESSION_FIELD(e->layout_root);
  SESSION_FIELD(e->tab_width); SESSION_FIELD(e->find_home);
  SESSION_FIELD(e->panes); SESSION_FIELD(e->layout_nodes);
  SESSION_FIELD(e->search); SESSION_FIELD(e->search_len); SESSION_FIELD(e->search_reverse);
  if (e->active_pane < 0 || e->active_pane >= e->n_panes || e->tab_width < 1 ||
      e->layout_root < 0 || e->layout_root >= e->n_layout_nodes ||
      e->search_len >= sizeof(e->search) || e->search[e->search_len]) return -1;
  for (int i = 0; i < e->n_buffers; i++) {
    if ((!writing && !reserve_buffer_slot(e, i)) || session_buffer(f, writing, &e->buffers[i])) return -1;
  }
  for (int i = 0; i < e->n_buffers; i++)
    if (e->buffers[i].kind == BUFFER_REVIEW && e->buffers[i].review_source >= e->n_buffers) return -1;
  SESSION_FIELD(e->n_kills); SESSION_FIELD(e->kill_head);
  if (e->n_kills < 0 || e->n_kills > KILL_RING_MAX || e->kill_head < 0 || e->kill_head >= KILL_RING_MAX) return -1;
  for (int i = 0; i < KILL_RING_MAX; i++) {
    output * o = &e->kill_ring[i];
    if (session_blob(f, writing, &o->data, &o->len)) return -1;
    if (!writing) o->cap = o->len + 1;
  }
  for (int i = 0; i < e->n_panes; i++) {
    pane * p = &e->panes[i];
    if (p->buffer < 0 || p->buffer >= e->n_buffers || p->wrap < 0 || p->wrap > 2) return -1;
    size_t len = buffer_len(&e->buffers[p->buffer]);
    if (p->cursor > len || p->top > len || (p->mark_active && p->mark > len)) return -1;
  }
  // Each reachable layout node and pane must occur exactly once.
  int stack[LAYOUT_MAX], used[LAYOUT_MAX] = {0}, panes[PANE_MAX] = {0}, n = 0;
  stack[n++] = e->layout_root;
  while (n) {
    int i = stack[--n];
    if (i < 0 || i >= e->n_layout_nodes || used[i]++) return -1;
    layout_node * node = &e->layout_nodes[i];
    if (node->split == LAYOUT_LEAF) {
      if (node->pane < 0 || node->pane >= e->n_panes || panes[node->pane]++) return -1;
    } else {
      if ((node->split != LAYOUT_ROWS && node->split != LAYOUT_COLS) || n + 2 > LAYOUT_MAX) return -1;
      stack[n++] = node->first; stack[n++] = node->second;
    }
  }
  for (int i = 0; i < e->n_panes; i++) if (!panes[i]) return -1;
  return 0;
}
#undef SESSION_FIELD

static int session_save(edit_state * e) {
  char path[PATH_SIZE], tmp[PATH_SIZE], cwd[PATH_SIZE] = {0};
  if (session_path(path, sizeof(path), true) || !getcwd(cwd, sizeof(cwd)) ||
      snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path) >= (int)sizeof(tmp)) return -1;
  int fd = mkstemp(tmp);
  if (fd < 0) return -1;
  FILE * f = fdopen(fd, "wb");
  if (!f) { close(fd); unlink(tmp); return -1; }
  save_pane_state(e);
  int rc = session_state(f, true, e, cwd);
  if (fflush(f) || fsync(fd)) rc = -1;
  if (fclose(f)) rc = -1;
  if (!rc) rc = rename(tmp, path);
  if (rc) unlink(tmp);
  return rc;
}

static int session_restore(edit_state * e) {
  char path[PATH_SIZE], cwd[PATH_SIZE];
  if (session_path(path, sizeof(path), false)) return 0;
  FILE * f = fopen(path, "rb");
  if (!f) return errno == ENOENT ? 0 : -1;
  edit_state saved;
  init_state(&saved);
  int rc = session_state(f, false, &saved, cwd);
  if (fgetc(f) != EOF) rc = -1;
  fclose(f);
  if (!rc && chdir(cwd)) rc = -1;
  if (rc) { buffers_free(&saved); kill_ring_free(&saved); return -1; }
  for (int i = 0; i < saved.n_buffers; i++) {
    buffer * b = &saved.buffers[i];
    struct stat st;
    if (b->kind == BUFFER_FILE && (stat(b->path, &st) ||
        st.st_size != b->disk_size || st.st_mtime != b->disk_mtime)) b->dirty = true;
  }
  *e = saved;
  if (saved.buffers == saved.initial_buffers) e->buffers = e->initial_buffers;
  refresh_buffer_list(e);
  return 1;
}

static int recent_save(const char * path) {
  char recent[PATH_SIZE];
  char lines[RECENT_MAX][PATH_SIZE];
  int n = 1;
  if (snprintf(lines[0], sizeof(lines[0]), "%s", path) >= (int) sizeof(lines[0])) return -1;
  if (recent_path(recent, sizeof(recent), true) != 0) return -1;

  FILE * f = fopen(recent, "r");
  if (f != NULL) {
    char * line = NULL;
    size_t cap = 0;
    while (n < RECENT_MAX && getline(&line, &cap, f) >= 0) {
      chomp(line);
      if (line[0] != '\0' && strlen(line) < PATH_SIZE && strcmp(line, path) != 0)
        snprintf(lines[n++], sizeof(lines[0]), "%s", line);
    }
    free(line);
    fclose(f);
  }

  f = fopen(recent, "w");
  if (f == NULL) return -1;
  for (int i = 0; i < n; i++) fprintf(f, "%s\n", lines[i]);
  return fclose(f);
}

static int run_config_load(const char * path, char * cmd, size_t n) {
  char config[PATH_SIZE];
  if (config_path(config, sizeof(config), false) != 0) return -1;
  FILE * f = fopen(config, "r");
  if (f == NULL) return -1;

  char * line = NULL;
  size_t cap = 0;
  int found = -1;
  bool per_file = false;
  while (getline(&line, &cap, f) >= 0) {
    chomp(line);
    const char * value;
    if (!strncmp(line, "run\t", 4)) {
      char * tab = strchr(line + 4, '\t');
      if (!tab) continue;
      *tab = '\0';
      if (strcmp(line + 4, path)) continue;
      value = tab + 1;
      per_file = true;
    } else if (!per_file && !strncmp(line, "run-default\t", 12)) value = line + 12;
    else continue;
    size_t len = strlen(value);
    bool space = !per_file && len && !isspace((unsigned char)value[len - 1]);
    if (len + space >= n) cmd[0] = '\0', found = -2;
    else {
      memcpy(cmd, value, len);
      if (space) cmd[len++] = ' ';
      cmd[len] = '\0';
      found = 0;
    }
  }
  free(line);
  fclose(f);
  return found;
}

static int run_config_save(const char * path, const char * cmd) {
  char config[PATH_SIZE];
  if (config_path(config, sizeof(config), true) != 0) return -1;

  output o = {0};
  FILE * f = fopen(config, "r");
  if (f != NULL) {
    char * line = NULL;
    size_t cap = 0;
    size_t path_len = strlen(path);
    while (getline(&line, &cap, f) >= 0) {
      if (strncmp(line, "run\t", 4) == 0 &&
          strncmp(line + 4, path, path_len) == 0 && line[4 + path_len] == '\t') continue;
      out_s(&o, line);
    }
    free(line);
    fclose(f);
  }
  if (o.len && o.data[o.len - 1] != '\n') out_s(&o, "\n");
  out_f(&o, "run\t%s\t%s\n", path, cmd);

  f = fopen(config, "w");
  if (f == NULL) {
    free(o.data);
    return -1;
  }
  if (o.data != NULL) fwrite(o.data, 1, o.len, f);
  free(o.data);
  return fclose(f);
}

static bool starts_with(const char * s, const char * prefix) {
  return strncmp(s, prefix, strlen(prefix)) == 0;
}

static bool regex_path(const char * s) {
  return strpbrk(s, ".*?|()[]{}") != NULL;
}

static void common_prefix(char * s, const char * t) {
  size_t i = 0;
  while (s[i] != '\0' && t[i] != '\0' && s[i] == t[i]) i++;
  while (i && ((unsigned char)t[i] & 0xc0) == 0x80) i--;
  s[i] = '\0';
}

static void path_parts(const char * path, char * dir, char * prefix, char * base) {
  const char * slash = strrchr(path, '/');
  if (slash == NULL) {
    snprintf(dir, PATH_SIZE, ".");
    prefix[0] = '\0';
    snprintf(base, PATH_SIZE, "%s", path);
    return;
  }

  size_t n = (size_t) (slash - path) + 1;
  snprintf(prefix, PATH_SIZE, "%.*s", (int) n, path);
  snprintf(base, PATH_SIZE, "%s", slash + 1);
  if (n == 1) snprintf(dir, PATH_SIZE, "/");
  else snprintf(dir, PATH_SIZE, "%.*s", (int) (n - 1), path);
}

static int path_parent(const char * path, char * dir, size_t n) {
  if (snprintf(dir, n, "%s", path) >= (int) n) return -1;
  char * slash = strrchr(dir, '/');
  if (slash == NULL) snprintf(dir, n, ".");
  else if (slash == dir) slash[1] = '\0';
  else *slash = '\0';
  return 0;
}

static bool directory_path(const char * path) {
  struct stat st;
  return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static int mkdir_p(const char * path) {
  char tmp[PATH_SIZE];
  if (snprintf(tmp, sizeof(tmp), "%s", path) >= (int) sizeof(tmp)) return -1;
  if (tmp[0] == '\0' || directory_path(tmp)) return 0;
  for (char * p = tmp + 1; *p != '\0'; p++) {
    if (*p != '/') continue;
    *p = '\0';
    if (tmp[0] != '\0' && mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
    *p = '/';
  }
  return mkdir(tmp, 0755) == 0 || errno == EEXIST ? 0 : -1;
}

static void find_set(edit_state * e, const char * path) {
  e->prompt_overflow = NULL;
  const char * home = getenv("HOME");
  size_t n = home ? strlen(home) : 0;
  if (n && strncmp(path, home, n) == 0 && (path[n] == '\0' || path[n] == '/'))
    snprintf(e->find_path, sizeof(e->find_path), "~%s", path + n);
  else snprintf(e->find_path, sizeof(e->find_path), "%s", path);
  e->find_len = strlen(e->find_path);
  e->find_pos = e->find_len;
}

static bool find_name_matches(const char * name, const char * base, bool regex) {
  int start = -1;
  int end = -1;
  if (base[0] == '\0') return true;
  return regex ? smart_match(base, name, strlen(name), &start, &end) == 1 :
    starts_with(name, base);
}

static void find_complete_line(output * o, const char * name, const char * path) {
  char abs[PATH_SIZE];
  if (path_absolute(path, abs, sizeof(abs)) != 0) snprintf(abs, sizeof(abs), "%s", path);
  out_f(o, "%s%s\t%s%s\n", name, directory_path(abs) ? "/" : "",
        abs, directory_path(abs) ? "/" : "");
}

static void find_close_created_pane(edit_state * e) {
  if (! e->find_created_pane || e->find_pane < 0 || e->find_pane >= e->n_panes)
    return;
  int keep = e->active_pane == e->find_pane ? -1 : e->active_pane;
  e->active_pane = e->find_pane;
  cmd_close_pane(e, 0);
  if (keep >= 0) {
    if (keep > e->find_pane) keep--;
    if (keep < e->n_panes) e->active_pane = keep;
  }
  e->find_pane = -1;
  e->find_created_pane = false;
}

static size_t footer_message_cols(edit_state * e) {
  size_t limit = (size_t) e->cols;
  size_t hint = strlen(HELP_HINT);
  return (limit > hint) ? limit - hint : 0;
}

static int largest_other_pane(edit_state * e) {
  int best = -1;
  int area = -1;
  for (int i = 0; i < e->n_panes; i++) {
    if (i == e->active_pane) continue;
    pane_rect r = pane_area(e, i);
    int a = r.rows * r.cols;
    if (a > area) best = i, area = a;
  }
  return best;
}

// Group directories first, then sort candidate names alphabetically.
static int find_candidate_order(const void * a, const void * b) {
  const char * left = *(const char * const *) a;
  const char * right = *(const char * const *) b;
  const char * lt = strchr(left, '\t');
  const char * rt = strchr(right, '\t');
  bool ld = lt && lt > left && lt[-1] == '/';
  bool rd = rt && rt > right && rt[-1] == '/';
  return ld != rd ? (ld ? -1 : 1) : strcmp(left, right);
}

// Count displayed characters in a candidate label, excluding its stored path.
static int find_label_width(const char * line) {
  int width = 0;
  for (; *line && *line != '\t'; line++)
    if (((unsigned char) *line & 0xc0) != 0x80) width++;
  return width;
}

static int show_find_completions(edit_state * e, output * paths) {
  int bnum = find_buffer(e);
  if (bnum < 0) {
    if (!reserve_buffer_slot(e, e->n_buffers)) return set_status(e, "cannot allocate buffer"), 0;
    bnum = e->n_buffers++;
  }
  // Keep full paths for selection, but display only the sorted names.
  size_t count = 0;
  for (size_t i = 0; i < paths->len; i++) if (paths->data[i] == '\n') count++;
  char ** lines = malloc((count ? count : 1) * sizeof(*lines));
  if (lines == NULL) return -1;
  char * line = paths->data;
  size_t at = 0;
  for (size_t i = 0; i < paths->len; i++) if (paths->data[i] == '\n') {
    paths->data[i] = '\0';
    lines[at++] = line;
    line = paths->data + i + 1;
  }
  qsort(lines, count, sizeof(*lines), find_candidate_order);
  output sorted = {0};
  for (size_t i = 0; i < count; i++) out_f(&sorted, "%s\n", lines[i]);
  int rc = buffer_set_text(&e->buffers[bnum], "*find completions*", BUFFER_FIND,
                           sorted.data ? sorted.data : "");
  free(sorted.data);
  if (rc != 0) return free(lines), set_status(e, "completion failed"), 0;
  e->buffers[bnum].read_only = true;

  int target = (e->find_pane >= 0 && e->find_pane < e->n_panes) ?
    e->find_pane : largest_other_pane(e);
  if (target < 0) {
    pane_rect r = pane_area(e, e->active_pane);
    int old = e->n_panes;
    split_pane(e, r.cols >= r.rows ? LAYOUT_COLS : LAYOUT_ROWS);
    if (e->n_panes == old) return free(lines), 0;
    target = e->active_pane + 1;
    e->find_created_pane = true;
  }

  // Use one column per group, or two per group only when all names fit.
  size_t dirs = 0;
  int dir_width = 2, file_width = 2;
  for (size_t i = 0; i < count; i++) {
    char * tab = strchr(lines[i], '\t');
    bool dir = tab && tab > lines[i] && tab[-1] == '/';
    int width = find_label_width(lines[i]) + 2;
    if (dir) {
      dirs++;
      if (width > dir_width) dir_width = width;
    } else if (width > file_width) file_width = width;
  }
  int available = pane_area(e, target).cols;
  int group_columns = dirs && dirs < count && dir_width + file_width <= available ? 1 : 0;
  if (group_columns && 2 * (dir_width + file_width) <= available) group_columns = 2;
  if (group_columns) {
    size_t dir_rows = (dirs + group_columns - 1) / group_columns;
    size_t file_rows = (count - dirs + group_columns - 1) / group_columns;
    size_t rows = dir_rows > file_rows ? dir_rows : file_rows;
    output grid = {0};
    for (size_t row = 0; row < rows; row++) {
      const char * entries[4] = {0};
      for (int col = 0; col < 2 * group_columns; col++) {
        bool dir = col < group_columns;
        size_t index = dir ? (size_t) col * dir_rows + row :
          dirs + (size_t) (col - group_columns) * file_rows + row;
        bool present = dir ? row < dir_rows && index < dirs : row < file_rows && index < count;
        const char * entry = present ? lines[index] : "";
        entries[col] = entry;
        const char * tab = strchr(entry, '\t');
        size_t bytes = tab ? (size_t) (tab - entry) : 0;
        out_add(&grid, entry, bytes);
        int width = dir ? dir_width : file_width;
        for (int n = find_label_width(entry); n < width; n++) out_s(&grid, " ");
      }
      // Store a path for each displayed cell so selection cannot confuse columns.
      for (int col = 0; col < 2 * group_columns; col++) {
        const char * tab = strchr(entries[col], '\t');
        out_f(&grid, "\t%s", tab ? tab + 1 : "");
      }
      out_s(&grid, "\n");
    }
    rc = buffer_set_text(&e->buffers[bnum], "*find completions*", BUFFER_FIND, grid.data);
    free(grid.data);
    if (rc != 0) return free(lines), -1;
  }
  free(lines);
  e->buffers[bnum].read_only = true;
  e->buffers[bnum].find_group_columns = group_columns;
  e->buffers[bnum].find_dir_width = dir_width;
  e->buffers[bnum].find_file_width = file_width;

  e->find_pane = target;
  e->panes[target].buffer = bnum;
  e->panes[target].cursor = 0;
  e->panes[target].top = 0;
  e->panes[target].left_col = 0;
  e->panes[target].preferred_col = SIZE_MAX;
  e->panes[target].mark_active = false;
  e->panes[target].wrap = 0;
  refresh_buffer_list(e);
  set_status(e, "find file: %s", e->find_path);
  return 0;
}

static bool find_start_mkdir_prompt(edit_state * e, const char * path) {
  char parent[PATH_SIZE];
  if (path_parent(path, parent, sizeof(parent)) != 0) return false;
  if (directory_path(parent)) return false;
  snprintf(e->find_mkdir_dir, sizeof(e->find_mkdir_dir), "%s", parent);
  snprintf(e->find_mkdir_target, sizeof(e->find_mkdir_target), "%s", path);
  e->find_prompt = false;
  e->find_mkdir_prompt = true;
  set_status(e, "Create directory %s? y/n", parent);
  return true;
}

static int find_complete(edit_state * e, bool complete) {
  char dir[PATH_SIZE];
  char prefix[PATH_SIZE];
  char base[PATH_SIZE];
  char match[PATH_SIZE] = "";
  output paths = {0};
  int n = 0;

  char expanded[PATH_SIZE];
  if (path_absolute(e->find_path, expanded, sizeof(expanded)) != 0)
    return set_status(e, "bad path"), 0;
  path_parts(expanded, dir, prefix, base);
  bool regex = regex_path(base);
  DIR * d = opendir(dir);
  if (d == NULL) {
    if (! complete) {
      output empty = {0};
      show_find_completions(e, &empty);
    }
    return set_footer(e, "no such directory"), 0;
  }

  for (struct dirent * ent = readdir(d); ent != NULL; ent = readdir(d)) {
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
    if (! find_name_matches(ent->d_name, base, regex)) continue;
    if (n == 0) snprintf(match, sizeof(match), "%s", ent->d_name);
    else if (! regex) common_prefix(match, ent->d_name);
    char path[PATH_SIZE];
    if (snprintf(path, sizeof(path), "%s%s", prefix, ent->d_name) >= (int) sizeof(path)) {
      closedir(d);
      free(paths.data);
      return set_footer(e, "path too long"), 0;
    }
    find_complete_line(&paths, ent->d_name, path);
    n++;
  }
  closedir(d);

  if (! complete || n == 0) {
    int rc = 0;
    if (! complete || e->find_pane >= 0) rc = show_find_completions(e, &paths);
    if (n == 0) set_footer(e, "no match");
    free(paths.data);
    return rc;
  }
  if (base[0] == '\0' || (regex && n > 1)) {
    int rc = show_find_completions(e, &paths);
    free(paths.data);
    return rc;
  }

  char path[PATH_SIZE];
  if (snprintf(path, sizeof(path), "%s%s", prefix, match) >= (int) sizeof(path)) {
    free(paths.data);
    return set_footer(e, "path too long"), 0;
  }
  if (n == 1 && directory_path(path) && strlen(path) + 1 < sizeof(path))
    strcat(path, "/");
  if (n > 1) {
    show_find_completions(e, &paths);
  }
  find_set(e, path);
  set_status(e, "find file: %s", e->find_path);
  free(paths.data);
  if (e->find_pane >= 0) return find_complete(e, false);
  return 0;
}

static int dispatch(edit_state * e, int key);

static void load_grammar(edit_state * e) {
  const char * gp = getenv("EDIT_GRAMMAR");
  if (gp != NULL) {
    e->has_grammar = grammar_load(&e->grammar, gp) == 0;
    if (! e->has_grammar) fprintf(stderr, "edit: invalid or unreadable grammar: %s\n", gp);
  }
  else {
    grammar_load_default(&e->grammar);
    e->has_grammar = true;
  }
}

static volatile sig_atomic_t window_changed;
static volatile sig_atomic_t session_closing;

static void session_close_signal(int signum) {
  (void)signum;
  session_closing = 1;
}

// Remember resize requests even when they arrive before the input wait.
static void window_resized(int signum) {
  window_changed = 1;
  (void) signum;
}

static void get_window_size(edit_state * e) {
  struct winsize ws;
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) {
    bool resized = e->cols != ws.ws_col;
    if (resized)
      for (int i = 0; i < e->n_panes; i++)
        if (e->panes[i].wrap)
          e->panes[i].top = line_start(pane_buffer(e, &e->panes[i]), e->panes[i].top);
    e->rows = ws.ws_row;
    e->cols = ws.ws_col;
    if (resized && e->find_prompt && e->find_pane >= 0) {
      int active = e->active_pane;
      e->active_pane = e->find_origin_pane;
      find_complete(e, false);
      e->active_pane = active;
    }
  } else {
    e->rows = 24;
    e->cols = 80;
  }
}

static int raw_on(edit_state * e) {
  if (tcgetattr(STDIN_FILENO, &e->saved_termios) != 0) return -1;
  struct termios raw = e->saved_termios;
  raw.c_iflag &= (tcflag_t) ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
  raw.c_oflag &= (tcflag_t) ~(OPOST);
  raw.c_cflag |= CS8;
  raw.c_lflag &= (tcflag_t) ~(ECHO | ICANON | IEXTEN | ISIG);
  raw.c_cc[VMIN] = 1;
  raw.c_cc[VTIME] = 0;
  if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) return -1;
  e->raw_termios = raw;
  e->raw = true;
  return 0;
}

static int input_wait(edit_state * e, int usec, bool background) {
  sigset_t block, previous;
  sigemptyset(&block);
  sigaddset(&block, SIGWINCH);
  sigaddset(&block, SIGHUP);
  sigaddset(&block, SIGTERM);
  sigprocmask(SIG_BLOCK, &block, &previous);
  fd_set set;
  struct timespec tv = {usec / 1000000, (usec % 1000000) * 1000};
  FD_ZERO(&set);
  FD_SET(STDIN_FILENO, &set);
  fd_set writes;
  FD_ZERO(&writes);
  int maxfd = STDIN_FILENO;
  spell_state * s = &e->spell;
  if (background && e->run_pid && e->run_fd >= 0) {
    FD_SET(e->run_fd, &set);
    if (e->run_fd > maxfd) maxfd = e->run_fd;
  }
  if (background && s->pid) {
    FD_SET(s->output, &set);
    if (s->output > maxfd) maxfd = s->output;
    if (s->send.len > s->sent) {
      FD_SET(s->input, &writes);
      if (s->input > maxfd) maxfd = s->input;
    }
  }
  // Unblock SIGWINCH atomically with waiting so a resize cannot be lost.
  int ready = window_changed || session_closing ? 0 : e->input.len > 0 ? 1 :
    (pselect(maxfd + 1, &set, &writes, NULL, usec < 0 ? NULL : &tv, &previous) > 0 &&
     FD_ISSET(STDIN_FILENO, &set));
  sigprocmask(SIG_SETMASK, &previous, NULL);
  return ready;
}

static int input_read(edit_state * e, char * c) {
  if (e->input.len > 0) {
    *c = e->input.data[0];
    memmove(e->input.data, e->input.data + 1, --e->input.len);
    return 1;
  }
  return read(STDIN_FILENO, c, 1) == 1;
}

static void input_clear(edit_state * e) {
  e->input.len = 0;
}

static void input_unread(edit_state * e, char c) {
  if (e->input.len + 2 > e->input.cap) {
    size_t cap = e->input.cap ? e->input.cap * 2 : 64;
    char * data = realloc(e->input.data, cap);
    if (data == NULL) return;
    e->input.data = data;
    e->input.cap = cap;
  }
  memmove(e->input.data + 1, e->input.data, e->input.len);
  e->input.data[0] = c;
  e->input.len++;
}

static int mouse_wheel_key(int button) {
  if ((button & 64) == 0) return -1;
  int dir = button & 3;
  if ((button & 4) && dir == 0) return KEY_LEFT;
  if ((button & 4) && dir == 1) return KEY_RIGHT;
  if (dir == 0) return KEY_UP;
  if (dir == 1) return KEY_DOWN;
  if (dir == 2) return KEY_LEFT;
  if (dir == 3) return KEY_RIGHT;
  return -1;
}

static key_event read_key_event(edit_state * e, int timeout_ms) {
  key_event ev;
  memset(&ev, 0, sizeof(ev));
  ev.key = -1;
  ev.start_ms = now_ms();

  if (! input_wait(e, timeout_ms < 0 ? -1 : timeout_ms * 1000, true)) {
    ev.end_ms = now_ms();
    snprintf(ev.kind, sizeof(ev.kind), "timeout");
    return ev;
  }

  char c;
  if (! input_read(e, &c)) return ev;
  unsigned char uc = (unsigned char) c;
  ev.raw[ev.n_raw++] = uc;
  if (uc != KEY_ESC) {
    int need = (uc >= 0xf0) ? 4 : (uc >= 0xe0) ? 3 : (uc >= 0xc0) ? 2 : 1;
    while (ev.n_raw < need && ev.n_raw < (int) sizeof(ev.raw)) {
      if (! input_wait(e, 20000, false)) break;
      if (! input_read(e, &c)) break;
      ev.raw[ev.n_raw++] = (unsigned char) c;
    }
    if (ev.n_raw == 2 && ev.raw[0] == 0xc6 && ev.raw[1] == 0x92) ev.key = KEY_META('f');
    else if (ev.n_raw == 3 && ev.raw[0] == 0xe2 && ev.raw[1] == 0x88 && ev.raw[2] == 0xab) ev.key = KEY_META('b');
    else if (ev.n_raw == 3 && ev.raw[0] == 0xe2 && ev.raw[1] == 0x88 && ev.raw[2] == 0x82) ev.key = KEY_META('d');
    else if (ev.n_raw == 3 && ev.raw[0] == 0xe2 && ev.raw[1] == 0x88 && ev.raw[2] == 0x91) ev.key = KEY_META('w');
    else if (ev.n_raw == 3 && ev.raw[0] == 0xe2 && ev.raw[1] == 0x88 && ev.raw[2] == 0x9a) ev.key = KEY_META('v');
    else if (ev.n_raw == 2 && ev.raw[0] == 0xc2 && ev.raw[1] == 0xae) ev.key = KEY_META('r');
    else if (ev.n_raw == 2 && ev.raw[0] == 0xcb && ev.raw[1] == 0x9c) ev.key = KEY_META('n');
    else if (ev.n_raw == 2 && ev.raw[0] == 0xcf && ev.raw[1] == 0x80) ev.key = KEY_META('p');
    else if (ev.n_raw == 2 && ev.raw[0] == 0xc2 && ev.raw[1] == 0xaf) ev.key = KEY_META('<');
    else if (ev.n_raw == 2 && ev.raw[0] == 0xcb && ev.raw[1] == 0x98) ev.key = KEY_META('>');
    else if (ev.n_raw == 3 && ev.raw[0] == 0xef && ev.raw[1] == 0xac && ev.raw[2] == 0x81) ev.key = KEY_META('%');
    else if (ev.n_raw == 3 && !memcmp(ev.raw, "\xe2\x80\xa6", 3)) ev.key = KEY_META(';');
    if (ev.key >= KEY_META(0)) {
      snprintf(ev.kind, sizeof(ev.kind), "mac-option");
      ev.end_ms = now_ms();
      return ev;
    }
    ev.key = (uc & 0x80) ? KEY_META(uc & 0x7f) : uc;
    snprintf(ev.kind, sizeof(ev.kind), "%s", (uc & 0x80) ? "high-meta" : "plain");
    ev.end_ms = now_ms();
    return ev;
  }

  char seq[32];
  int n = 0;
  while (n < (int) sizeof(seq)) {
    if (! input_wait(e, 20000, false)) break;
    if (! input_read(e, &seq[n])) break;
    if (ev.n_raw < (int) sizeof(ev.raw)) ev.raw[ev.n_raw++] = (unsigned char) seq[n];
    n++;
    if ((n == 1) && ((seq[0] != '[') && (seq[0] != 'O'))) break;
    if ((seq[0] == 'O') && (n == 2)) break;
    if ((seq[0] == '[') && (n == 2) && seq[1] == 'M') {
      while (n < 5 && input_wait(e, 20000, false) && input_read(e, &seq[n])) {
        if (ev.n_raw < (int) sizeof(ev.raw)) ev.raw[ev.n_raw++] = (unsigned char) seq[n];
        n++;
      }
      break;
    }
    if ((seq[0] == '[') && (n > 1) &&
        (seq[n-1] >= '@') && (seq[n-1] <= '~')) {
      break;
    }
  }

  ev.end_ms = now_ms();
  if (n == 1) {
    ev.key = KEY_META((unsigned char) seq[0]);
    snprintf(ev.kind, sizeof(ev.kind), "esc-meta");
    return ev;
  }
  if (n < 2) {
    ev.key = KEY_ESC;
    snprintf(ev.kind, sizeof(ev.kind), "plain-esc");
    return ev;
  }
  char final = seq[n-1];
  if ((seq[0] == '[') || (seq[0] == 'O')) {
    snprintf(ev.kind, sizeof(ev.kind), "%s", seq[0] == '[' ? "csi" : "ss3");
    int button, x, y;
    if (final == '~' && sscanf(seq, "[778;%u;%d;%d", &ev.spell_request, &y, &x) == 3 &&
        ev.spell_request && x > 0 && y > 0) {
      ev.key = KEY_SPELL_MENU;
      ev.mouse_row = y - 1; ev.mouse_col = x - 1;
    } else if (final == '~' && sscanf(seq, "[779;%u;%d", &ev.spell_request, &ev.spell_choice) == 2 &&
               ev.spell_request && ev.spell_choice >= 0 && ev.spell_choice <= 9) ev.key = KEY_SPELL_PICK;
    else if (seq[0] == '[' && (final == 'M' || final == 'm') &&
        sscanf(seq, "[<%d;%d;%d", &button, &x, &y) == 3) {
      snprintf(ev.kind, sizeof(ev.kind), "sgr-mouse");
      ev.key = mouse_wheel_key(button);
      ev.wheel = ev.key >= 0;
      if (ev.key < 0 && ((final == 'M' && (button == 0 || button == 2 || button == 32)) ||
          (final == 'm' && button == 0))) {
        ev.key = KEY_MOUSE;
        ev.mouse_button = final == 'm' ? 3 : button;
        ev.mouse_col = x - 1;
        ev.mouse_row = y - 1;
      }
    } else if (seq[0] == '[' && n == 5 && memcmp(seq, "[M", 2) == 0) {
      button = (unsigned char) seq[2] - 32;
      snprintf(ev.kind, sizeof(ev.kind), "x10-mouse");
      ev.key = mouse_wheel_key(button);
      ev.wheel = ev.key >= 0;
      if (ev.key < 0 && (button == 0 || button == 2 || button == 3 || button == 32)) {
        ev.key = KEY_MOUSE;
        ev.mouse_button = button;
        ev.mouse_col = (unsigned char) seq[3] - 33;
        ev.mouse_row = (unsigned char) seq[4] - 33;
      }
    } else if (n == 2 && !memcmp(seq, "[Z", 2)) ev.key = KEY_BACKTAB;
    else if (seq[0] == '[' && n == 5 && memcmp(seq, "[200~", 5) == 0) ev.key = KEY_PASTE_START;
    else if (seq[0] == '[' && n == 5 && memcmp(seq, "[201~", 5) == 0) ev.key = KEY_PASTE_END;
    else if ((n == 6 && !memcmp(seq, "[13;2u", 6)) ||
             (n == 9 && !memcmp(seq, "[27;2;13~", 9))) ev.key = KEY_SHIFT_ENTER;
    else if ((n == 6 && !memcmp(seq, "[47;5u", 6)) ||
             (n == 9 && !memcmp(seq, "[27;5;47~", 9))) ev.key = KEY_CTRL('_');
    else if (final == 'A') ev.key = KEY_UP;
    else if (final == 'B') ev.key = KEY_DOWN;
    else if (final == 'C') ev.key = KEY_RIGHT;
    else if (final == 'D') ev.key = KEY_LEFT;
    else ev.key = KEY_ESC;
    return ev;
  }
  ev.key = KEY_ESC;
  snprintf(ev.kind, sizeof(ev.kind), "unknown-esc");
  return ev;
}

static void raw_off(edit_state * e) {
  if (e->raw) tcsetattr(STDIN_FILENO, TCSAFLUSH, &e->saved_termios);
  e->raw = false;
}

static void split_rect(layout_node * n, pane_rect r, pane_rect * a, pane_rect * b) {
  *a = r;
  *b = r;
  if (n->split == LAYOUT_COLS) {
    a->cols = r.cols / 2 + r.cols % 2;
    b->col = r.col + a->cols;
    b->cols = r.cols - a->cols;
    // Give the divider its own column between the panes.
    a->cols--;
  } else {
    a->rows = r.rows / 2 + r.rows % 2;
    b->row = r.row + a->rows;
    b->rows = r.rows - a->rows;
  }
}

static void layout_rects_rec(edit_state * e, int node, pane_rect r, pane_rect rects[PANE_MAX]) {
  layout_node * n = &e->layout_nodes[node];
  if (n->split == LAYOUT_LEAF) {
    if (n->pane >= 0 && n->pane < PANE_MAX) rects[n->pane] = r;
    return;
  }
  pane_rect a;
  pane_rect b;
  split_rect(n, r, &a, &b);
  layout_rects_rec(e, n->first, a, rects);
  layout_rects_rec(e, n->second, b, rects);
}

static void pane_rects(edit_state * e, pane_rect rects[PANE_MAX]) {
  memset(rects, 0, sizeof(pane_rect) * PANE_MAX);
  int prompt_rows = e->comment_prompt ? 2 : 1;
  pane_rect root = {0, 0, (e->rows > prompt_rows) ? e->rows - prompt_rows : 1, e->cols};
  layout_rects_rec(e, e->layout_root, root, rects);
}

static pane_rect pane_area(edit_state * e, int i) {
  pane_rect rects[PANE_MAX];
  pane_rects(e, rects);
  return rects[i];
}

static int pane_body_rows(edit_state * e, int i) {
  pane_rect r = pane_area(e, i);
  return (r.rows > 1) ? r.rows - 1 : 1;
}

static int pane_cols(edit_state * e, int i) {
  return pane_area(e, i).cols;
}

static size_t pane_wrap_width(edit_state * e, pane * p) {
  int cols = pane_cols(e, (int) (p - e->panes));
  return cols > 0 ? (size_t) cols : 1;
}

static size_t visual_row_end(edit_state * e, pane * p, size_t pos, size_t width,
                             bool * full, bool * newline) {
  buffer * b = pane_buffer(e, p);
  size_t logical_start = line_start(b, pos);
  if (b->wrapped_start != logical_start || b->wrapped_width != width ||
      b->wrapped_mode != p->wrap || b->wrapped_tab != e->tab_width) {
    b->n_wrapped = 0;
    b->wrapped_start = logical_start;
    b->wrapped_width = width;
    b->wrapped_mode = p->wrap;
    b->wrapped_tab = e->tab_width;
  }
  size_t lo = 0, hi = b->n_wrapped;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (b->wrapped[mid].start < pos) lo = mid + 1;
    else hi = mid;
  }
  if (lo < b->n_wrapped && b->wrapped[lo].start == pos) {
    *full = b->wrapped[lo].full;
    *newline = b->wrapped[lo].newline;
    return b->wrapped[lo].next;
  }
  size_t len = buffer_len(b);
  size_t shown = 0;
  size_t row_start = pos;
  size_t boundary = pos;
  size_t col = visual_col(e, b, line_start(b, pos), pos);
  *full = false;
  *newline = false;
  while (pos < len && buffer_at(b, pos) != '\n' && shown < width) {
    size_t bytes = utf8_len_at(b, pos, len);
    size_t w = char_width(e, b, pos, col);
    shown += (w > width - shown) ? width - shown : w;
    col += w;
    pos += bytes;
    if (isspace((unsigned char) buffer_at(b, pos - 1))) boundary = pos;
  }
  // Break after whitespace when the next character continues a word.
  if (p->wrap == 2 && pos < len && buffer_at(b, pos) != '\n' &&
      ! isspace((unsigned char) buffer_at(b, pos)) && boundary > row_start &&
      boundary < pos) {
    pos = boundary;
    *full = true;
    goto remember;
  }
  *full = shown == width;
  // Keep the insertion point on a blank continuation row when the line fills the grid.
  if (*full) goto remember;
  if (pos < len && buffer_at(b, pos) == '\n') {
    *newline = true;
    pos++;
  }
remember:
  if (b->n_wrapped == b->wrapped_cap) {
    size_t cap = b->wrapped_cap ? b->wrapped_cap * 2 : 64;
    wrap_point * points = realloc(b->wrapped, cap * sizeof(*points));
    if (!points) return pos;
    b->wrapped = points;
    b->wrapped_cap = cap;
  }
  memmove(b->wrapped + lo + 1, b->wrapped + lo,
          (b->n_wrapped - lo) * sizeof(*b->wrapped));
  b->wrapped[lo] = (wrap_point){row_start, pos, *full, *newline};
  b->n_wrapped++;
  return pos;
}

static size_t visual_row_next(edit_state * e, pane * p, size_t pos, size_t width) {
  bool full;
  bool newline;
  return visual_row_end(e, p, pos, width, &full, &newline);
}

static bool visual_row_before_cursor(size_t next, size_t cursor,
                                     bool full, bool newline) {
  return next < cursor || (next == cursor && (full || newline));
}

static size_t visual_row_prev(edit_state * e, pane * p, size_t pos, size_t width) {
  buffer * b = pane_buffer(e, p);
  size_t start = line_start(b, pos);
  if (start == pos && pos > 0) start = prev_line(b, pos);
  visual_row_next(e, p, start, width);
  size_t lo = 0, hi = b->n_wrapped;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (b->wrapped[mid].start < pos) lo = mid + 1;
    else hi = mid;
  }
  if (lo) start = b->wrapped[lo - 1].start;
  size_t prev = start;
  for (size_t row = start; row < pos;) {
    size_t next = visual_row_next(e, p, row, width);
    if (next >= pos) return row;
    if (next <= row) return prev;
    prev = row;
    row = next;
  }
  return prev;
}

static size_t wrapped_cursor(pane * p) {
  return p->cursor - (p->wrap_end && p->wrap_end == p->cursor);
}

static size_t visual_row_at_cursor(edit_state * e, pane * p, size_t width) {
  buffer * b = pane_buffer(e, p);
  size_t cursor = wrapped_cursor(p);
  size_t row = line_start(b, cursor);
  // Prime the cache key before looking up a nearby wrapped row.
  visual_row_next(e, p, row, width);
  size_t lo = 0, hi = b->n_wrapped;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (b->wrapped[mid].start <= cursor) lo = mid + 1;
    else hi = mid;
  }
  if (lo) row = b->wrapped[lo - 1].start;
  while (row < cursor) {
    bool full;
    bool newline;
    size_t next = visual_row_end(e, p, row, width, &full, &newline);
    if (next <= row || ! visual_row_before_cursor(next, cursor, full, newline)) break;
    row = next;
  }
  return row;
}

static size_t visual_row_column(edit_state * e, buffer * b, size_t row, size_t pos) {
  return visual_col(e, b, line_start(b, pos), pos) -
    visual_col(e, b, line_start(b, row), row);
}

static size_t visual_row_column_pos(edit_state * e, pane * p, size_t row, size_t col) {
  buffer * b = pane_buffer(e, p);
  size_t pos = visual_column_pos(e, b, line_start(b, row),
                                 visual_col(e, b, line_start(b, row), row) + col);
  if (p->wrap == 2) {
    bool full, newline;
    size_t end = visual_row_end(e, p, row, pane_wrap_width(e, p), &full, &newline);
    if (pos >= end && end > row && (full || newline)) pos = utf8_prev_pos(b, end);
  }
  return pos;
}

static int file_rows_from(buffer * b, size_t top, int limit) {
  size_t len = buffer_len(b);
  int rows = 0;
  if (len == 0) return 1;
  while (top < len && rows < limit) {
    rows++;
    top = next_line(b, top);
  }
  if (len > 0 && buffer_at(b, len - 1) == '\n') rows++;
  return rows;
}

static int visual_rows_from(edit_state * e, pane * p, size_t top, size_t width, int limit) {
  buffer * b = pane_buffer(e, p);
  size_t len = buffer_len(b);
  int rows = 0;
  bool full = false, newline;
  if (len == 0) return 1;
  while (top < len && rows < limit) {
    rows++;
    size_t next = visual_row_end(e, p, top, width, &full, &newline);
    if (next <= top) break;
    top = next;
  }
  if (full || (len > 0 && buffer_at(b, len - 1) == '\n')) rows++;
  return rows;
}

static void ensure_pane_visible(edit_state * e, pane * p, int body_rows) {
  buffer * b = pane_buffer(e, p);
  size_t cursor = p->cursor;
  size_t width = pane_wrap_width(e, p);

  if (p->wrap) {
    cursor = wrapped_cursor(p);
    if (cursor < p->top) p->top = line_start(b, cursor);
    for (;;) {
      size_t pos = p->top;
      int row = 0;
      while (pos < cursor && row < body_rows) {
        bool full;
        bool newline;
        size_t next = visual_row_end(e, p, pos, width, &full, &newline);
        if (next <= pos || ! visual_row_before_cursor(next, cursor, full, newline)) break;
        row++;
        pos = next;
      }
      if (row < body_rows) break;
      p->top = visual_row_next(e, p, p->top, width);
    }
    while (!p->recenter && p->top > 0 &&
           visual_rows_from(e, p, p->top, width, body_rows) < body_rows)
      p->top = visual_row_prev(e, p, p->top, width);
    p->left_col = 0;
    return;
  }

  if (cursor < p->top) p->top = line_start(b, cursor);
  for (;;) {
    size_t pos = p->top;
    int row = 0;
    while (pos < cursor) {
      if (buffer_at(b, pos) == '\n') row++;
      pos++;
    }
    if (row < body_rows) break;
    p->top = next_line(b, p->top);
  }
  while (!p->recenter && p->top > 0 && file_rows_from(b, p->top, body_rows) < body_rows)
    p->top = prev_line(b, p->top);

  int cols = pane_cols(e, (int) (p - e->panes));
  size_t limit = cols > 0 ? (size_t) cols - 1 : 0;
  size_t col = visual_col(e, b, line_start(b, cursor), cursor);
  if (col < p->left_col) p->left_col = col;
  else if (col > p->left_col + limit) p->left_col = col - limit;
}

static void ensure_visible(edit_state * e) {
  ensure_pane_visible(e, active_pane(e), pane_body_rows(e, e->active_pane));
}

static int pane_at(edit_state * e, int row, int col, pane_rect rects[PANE_MAX]) {
  for (int i = 0; i < e->n_panes; i++)
    if (row >= rects[i].row && row < rects[i].row + rects[i].rows &&
        col >= rects[i].col && col < rects[i].col + rects[i].cols)
      return i;
  return -1;
}

static void comment_prompt_position(edit_state * e, int cols, size_t * first,
                                    int * row, size_t * col);
static bool begin_comment(edit_state * e, int source, int index, size_t pos);

// Only the text below "### Comment" opens an existing comment.
static int review_comment_at(buffer * b, size_t pos, size_t * text_pos) {
  int comment = -1;
  for (int i = 0; i < b->n_review; i++) {
    review_row * r = &b->review[i];
    if (r->style == REVIEW_COMMENT_HEAD) comment++;
    if (i == 0 || comment < 0 || r->style != REVIEW_COMMENT ||
        strcmp(b->review[i - 1].text, "### Comment")) continue;
    size_t start = r->offset + 2;
    size_t end = r->offset + strlen(r->text);
    if (pos >= start && pos <= end) {
      *text_pos = pos - start;
      return comment;
    }
  }
  return -1;
}

static int mouse_click(edit_state * e, key_event * ev) {
  if (ev->mouse_button == 3) {
    e->mouse_down = false;
    if (active_pane(e)->mouse_mark && active_pane(e)->mark == active_pane(e)->cursor)
      clear_mark(e);
    return 0;
  }
  bool drag = ev->mouse_button == 32;
  if (drag && !e->mouse_down) return 0;
  // Map the visible two-row comment viewport back to its text cursor.
  if (e->comment_prompt && ev->mouse_row >= e->rows - 2 &&
      ev->mouse_row < e->rows && ev->mouse_col >= 0 && ev->mouse_col < e->cols) {
    if (drag && e->mouse_pane != -1) return 0;
    if (ev->mouse_button == 0) e->mouse_down = true, e->mouse_pane = -1;
    size_t first, col;
    int row;
    comment_prompt_position(e, e->cols, &first, &row, &col);
    size_t target = (first + (size_t) (ev->mouse_row - (e->rows - 2))) * (size_t) e->cols +
      (size_t) ev->mouse_col;
    size_t label = strlen("comment: ");
    size_t pos = 0;
    if (target > label) {
      size_t count = target - label;
      while (pos < e->comment_len && count > 0) {
        pos++;
        while (pos < e->comment_len && ((unsigned char) e->comment[pos] & 0xc0) == 0x80) pos++;
        count--;
      }
    }
    if (drag && (!e->prompt_mark_active || e->prompt_mark_text != e->comment)) {
      e->prompt_mark_text = e->comment;
      e->prompt_mark = e->comment_pos;
      e->prompt_mark_active = true;
    } else if (!drag) clear_prompt_mark(e);
    e->comment_pos = pos;
    return 0;
  }
  if (e->comment_prompt) return 0;
  if (e->switch_default >= 0 || (prompt_footer_cursor(e) && ! e->find_prompt)) return 0;
  pane_rect rects[PANE_MAX];
  pane_rects(e, rects);
  int i = pane_at(e, ev->mouse_row, ev->mouse_col, rects);
  if (i < 0) return 0;
  int body_rows = pane_body_rows(e, i);
  int local_row = ev->mouse_row - rects[i].row;
  if (local_row < 0 || local_row >= body_rows) return 0;
  if (drag && e->mouse_pane != i) return 0;
  if (ev->mouse_button == 0) e->mouse_down = true, e->mouse_pane = i;

  bool select = e->active_pane == i && pane_buffer(e, &e->panes[i])->kind == BUFFER_FIND;
  save_pane_state(e);
  e->active_pane = i;
  pane * p = active_pane(e);
  buffer * b = active_buffer(e);
  size_t pos = p->top;
  size_t width = pane_wrap_width(e, p);
  for (int row = 0; row < local_row; row++)
    pos = p->wrap ? visual_row_next(e, p, pos, width) : next_line(b, pos);

  size_t start = line_start(b, pos);
  size_t col = (size_t) (ev->mouse_col - rects[i].col);
  if (p->wrap) col += visual_col(e, b, start, pos);
  else col += p->left_col;
  size_t anchor = p->cursor;
  p->cursor = p->wrap == 2 ? visual_row_column_pos(e, p, pos, col - visual_col(e, b, start, pos)) :
    visual_column_pos(e, b, start, col);
  p->wrap_end = 0;
  p->preferred_col = SIZE_MAX;
  if (drag && !p->mark_active && p->cursor != anchor)
    p->mark = anchor, p->mark_active = p->mouse_mark = true;
  else if (!drag) p->mark_active = p->mouse_mark = false;
  if (ev->mouse_button == 0 && b->kind == BUFFER_REVIEW &&
      b->review_source >= 0 && b->review_source < e->n_buffers) {
    size_t text_pos;
    int comment = review_comment_at(b, p->cursor, &text_pos);
    if (comment >= 0) begin_comment(e, b->review_source, comment, text_pos);
  }
  refresh_buffer_list(e);
  return select ? cmd_insert(e, KEY_ENTER) : 0;
}

static int pane_cursor_row(edit_state * e, pane * p, int body_rows);

static void scroll_line_move(edit_state * e, int direction) {
  pane * p = active_pane(e);
  buffer * b = active_buffer(e);
  int body_rows = pane_body_rows(e, e->active_pane);
  ensure_pane_visible(e, p, body_rows);
  int row = pane_cursor_row(e, p, body_rows);
  int mid = body_rows / 2;

  if (direction < 0 && row < mid && p->top > 0)
    p->top = p->wrap ? visual_row_prev(e, p, p->top, pane_wrap_width(e, p)) : prev_line(b, p->top);
  else if (direction > 0 && row > mid) {
    size_t top = p->wrap ? visual_row_next(e, p, p->top, pane_wrap_width(e, p)) : next_line(b, p->top);
    int rows = p->wrap ? visual_rows_from(e, p, top, pane_wrap_width(e, p), body_rows) : file_rows_from(b, top, body_rows);
    if (top != p->top && rows >= body_rows) p->top = top;
  }
}

static void debug_log_render(edit_state * e, output * o);

static bool search_highlight_active(edit_state * e) {
  return e->search_len > 0 && (e->search_prompt || e->replace_phase);
}

static void paint_search(edit_state * e, const char * line, size_t len,
                         size_t start, const char ** sgrs) {
  if (! search_highlight_active(e) || len == 0) return;

  for (size_t from = 0; from < len;) {
    int a = -1;
    int z = -1;
    if (smart_match(e->search, line + from, len - from, &a, &z) != 1) return;

    size_t s = from + (size_t) a;
    size_t t = from + (size_t) z;
    if (t > len) t = len;
    if (t <= s) {
      from = s + 1;
      continue;
    }

    bool current = start + s == active_pane(e)->cursor;
    bool blink = e->raw && ((now_ms() / SEARCH_BLINK_MS) % 2);
    const char * sgr = current && ! blink ? SEARCH_CURRENT_SGR : SEARCH_SGR;
    for (size_t i = s; i < t; i++) sgrs[i] = sgr;
    from = t;
  }
}

static bool region_byte(pane * p, size_t pos) {
  size_t start;
  size_t end;
  return region_range(p, &start, &end) && pos >= start && pos < end;
}

// A character split across tokens takes the least likely scored part.
static const score_token * score_at(buffer * b, size_t start, size_t end) {
  size_t lo = 0, hi = b->n_scores;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (b->scores[mid].end <= start) lo = mid + 1;
    else hi = mid;
  }
  const score_token * token = NULL;
  for (; lo < b->n_scores && b->scores[lo].start < end; lo++) {
    const score_token * part = &b->scores[lo];
    if (!token || (part->probability >= 0 &&
                   (token->probability < 0 || part->probability < token->probability))) token = part;
  }
  return token;
}

static const char * score_tint(buffer * b, size_t start, size_t end) {
  const score_token * token = score_at(b, start, end);
  if (!token || token->probability < 0) return NULL;
  double p = token->probability;
  // Narrower probability bands in the tail distinguish highly unexpected tokens.
  return p < 0.000001 ? "48;2;135;48;45" : p < 0.0001 ? "48;2;113;58;38" :
         p < 0.01 ? "48;2;91;50;33" : p < 0.1 ? "48;2;73;44;32" :
         p < 0.5 ? "48;2;59;41;31" : "48;2;39;36;34";
}

static bool suggested_byte(buffer * b, size_t pos) {
  size_t visible = 0;
  if (! b->suggested) return false;
  for (int i = 0; i < b->n_atoms; i++) {
    track_atom * a = &b->atoms[i];
    if (a->kind == TRACK_DELETE) continue;
    if (pos < visible + a->len) return a->kind == TRACK_INSERT;
    visible += a->len;
  }
  return false;
}

// Measure distance to the nearest character in each comment's selected range.
static int nearest_comment(buffer * b, size_t pos) {
  int found = -1;
  size_t best = SIZE_MAX;
  for (int i = 0; i < b->n_comments; i++) {
    edit_comment * c = &b->comments[i];
    size_t last = c->end > c->start ? utf8_prev_pos(b, c->end) : c->start;
    size_t d = pos < c->start ? c->start - pos : pos > last ? pos - last : 0;
    if (d < best) found = i, best = d;
  }
  return found;
}

static int comment_byte(buffer * b, size_t pos, size_t cursor) {
  int found = nearest_comment(b, cursor);
  if (found >= 0 && pos >= b->comments[found].start && pos < b->comments[found].end)
    return 2;
  for (int i = 0; i < b->n_comments; i++)
    if (pos >= b->comments[i].start && pos < b->comments[i].end)
      return 1;
  return 0;
}

static track_atom * deleted_at(buffer * b, size_t pos) {
  size_t visible = 0;
  for (int i = 0; i < b->n_atoms; i++) {
    track_atom * a = &b->atoms[i];
    if (a->kind == TRACK_DELETE) {
      if (visible == pos) return a;
    } else visible += a->len;
    if (visible > pos) break;
  }
  return NULL;
}

static void grammar_state(grammar * g, syntax_point state) {
  g->triple_quote = state.quote;
  g->markdown_fence = state.fence;
  g->block_comment = state.block;
  g->string_interpolation = state.interpolation;
  g->swift_hashes = state.swift_hashes;
  g->python_depth = state.python_depth;
}

// Cache lexical state at line boundaries, extending only as far as the viewport needs.
static syntax_point syntax_before(buffer * b, size_t end) {
  size_t lo = 0, hi = b->n_syntax;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (b->syntax[mid].pos <= end) lo = mid + 1;
    else hi = mid;
  }
  syntax_point state = lo ? b->syntax[lo - 1] : (syntax_point){.pos = b->run_header_end};
  if (state.pos >= end) return state;
  grammar lexical = {0};
  grammar_state(&lexical, state);
  output line = {0};
  while (state.pos < end) {
    size_t stop = next_line(b, state.pos);
    if (stop > end) stop = end;
    line.len = 0;
    for (size_t i = state.pos; i < stop; i++) out_add(&line, &(char){buffer_at(b, i)}, 1);
    grammar_advance(&lexical, b->path, line.data, line.len, NULL, NULL);
    state.quote = lexical.triple_quote;
    state.fence = lexical.markdown_fence;
    state.block = lexical.block_comment;
    state.interpolation = lexical.string_interpolation;
    state.swift_hashes = lexical.swift_hashes;
    state.python_depth = lexical.python_depth;
    state.pos = stop;
    if (b->n_syntax && stop <= b->syntax[b->n_syntax - 1].pos) continue;
    if (b->n_syntax == b->syntax_cap) {
      size_t cap = b->syntax_cap ? b->syntax_cap * 2 : 64;
      syntax_point * points = realloc(b->syntax, cap * sizeof(*points));
      if (!points) continue;
      b->syntax = points;
      b->syntax_cap = cap;
    }
    b->syntax[b->n_syntax++] = state;
  }
  free(line.data);
  return state;
}

static void spell_show_choices(edit_state * e);
static int spell_cancel(edit_state * e);

static void spell_close(edit_state * e) {
  spell_state * s = &e->spell;
  if (s->input >= 0) close(s->input);
  if (s->output >= 0) close(s->output);
  s->input = s->output = -1;
  if (s->pid > 0) {
    kill(s->pid, SIGKILL);
    while (waitpid(s->pid, NULL, 0) < 0 && errno == EINTR) {}
  }
  s->pid = 0;
  s->pending = -1;
  free(s->send.data);
  s->send = (output){0};
  s->sent = s->received = 0;
}

static void spell_fail(edit_state * e, const char * message) {
  if (e->spell.choosing) spell_cancel(e);
  spell_close(e);
  e->spell.failed = true;
  e->spell.adding = false;
  e->spell.redraw = true;
  set_status(e, "spelling: %s (toggle to retry)", message);
}

static int spell_start(edit_state * e) {
  spell_state * s = &e->spell;
  if (s->pid) return 1;
  if (s->failed || !s->live) return 0;
  int input[2], reply[2];
  if (pipe(input) != 0) return spell_fail(e, "pipe failed"), 0;
  if (pipe(reply) != 0) {
    close(input[0]); close(input[1]);
    return spell_fail(e, "pipe failed"), 0;
  }
  const char * program = getenv("EDIT_ASPELL");
  const char * language = getenv("EDIT_SPELL_LANGUAGE");
  const char * personal = getenv("EDIT_SPELL_DICTIONARY");
  if (!language || !*language) language = "en_US";
  char dictionary[PATH_SIZE] = "";
  const char * home = getenv("HOME");
  if (personal && *personal) snprintf(dictionary, sizeof(dictionary), "%s", personal);
  else if (!strncmp(language, "en", 2) && home) {
    snprintf(dictionary, sizeof(dictionary), "%s/.aspell.en.pws", home);
    if (access(dictionary, R_OK) != 0) dictionary[0] = 0;
  }
  pid_t pid = fork();
  if (pid == 0) {
    dup2(input[0], STDIN_FILENO);
    dup2(reply[1], STDOUT_FILENO);
    dup2(reply[1], STDERR_FILENO);
    close(input[0]); close(input[1]); close(reply[0]); close(reply[1]);
    char * args[] = {(char *)(program && *program ? program : "aspell"), "-a",
      "--encoding=utf-8", "--mode=none", "--dont-save-repl", "--lang", (char *)language,
      dictionary[0] ? "--personal" : NULL, dictionary[0] ? dictionary : NULL, NULL};
    execvp(args[0], args);
    if (!program || !*program) {
      execv("/opt/homebrew/bin/aspell", args);
      execv("/usr/local/bin/aspell", args);
    }
    _exit(127);
  }
  close(input[0]); close(reply[1]);
  if (pid < 0) {
    close(input[1]); close(reply[0]);
    return spell_fail(e, "cannot start Aspell"), 0;
  }
  s->pid = pid;
  s->input = input[1]; s->output = reply[0];
  fcntl(s->input, F_SETFL, O_NONBLOCK);
  fcntl(s->output, F_SETFL, O_NONBLOCK);
  fcntl(s->input, F_SETFD, FD_CLOEXEC);
  fcntl(s->output, F_SETFD, FD_CLOEXEC);
  // Closed checker pipes are handled as errors, never as an editor-ending signal.
  signal(SIGPIPE, SIG_IGN);
  s->header = false; s->config_stage = 0;
  s->started_ms = now_ms();
  out_s(&s->send, "$$cr personal\n$$cr home-dir\n");
  return 1;
}

// A bounded word cache keeps current viewport entries across hash collisions.
static spell_word * spell_lookup(edit_state * e, const char * word, size_t n) {
  spell_state * s = &e->spell;
  if (!n || n >= SPELL_WORD_SIZE) return NULL;
  if (!s->cache) s->cache = calloc(SPELL_CACHE_SIZE, sizeof(*s->cache));
  if (!s->cache) return NULL;
  unsigned hash = 2166136261u;
  for (size_t i = 0; i < n; i++) hash = (hash ^ (unsigned char)word[i]) * 16777619u;
  int replace = -1;
  for (int i = 0; i < SPELL_CACHE_SIZE; i++) {
    int slot = (int)((hash + (unsigned)i) % SPELL_CACHE_SIZE);
    spell_word * w = &s->cache[slot];
    if (w->word && strlen(w->word) == n && !memcmp(w->word, word, n)) return w;
    if (!w->word) { replace = slot; break; }
    if (replace < 0 && slot != s->pending && w->seen != s->frame &&
        (!(s->choosing || s->adding) || strcmp(w->word, s->word))) replace = slot;
  }
  if (replace < 0) return NULL;
  spell_word * w = &s->cache[replace];
  char * copy = malloc(n + 1);
  if (!copy) return NULL;
  memcpy(copy, word, n); copy[n] = 0;
  free(w->word); free(w->suggestions);
  *w = (spell_word){.word = copy};
  return w;
}

static bool spell_saved(spell_state * s) {
  FILE * f = fopen(s->dictionary, "r");
  if (!f) return false;
  char * line = NULL;
  size_t cap = 0;
  bool found = false;
  // Verify disk contents as well as the checker's in-memory acceptance.
  while (getline(&line, &cap, f) >= 0) {
    line[strcspn(line, "\r\n")] = 0;
    if (!strcmp(line, s->word)) found = true;
  }
  free(line); fclose(f);
  return found;
}

static void spell_reply(edit_state * e, char * line) {
  spell_state * s = &e->spell;
  if (!s->header) {
    if (strncmp(line, "@(#)", 4)) { spell_fail(e, "Aspell did not start"); return; }
    s->header = true;
    return;
  }
  if (!strncmp(line, "Error:", 6)) { spell_fail(e, line); return; }
  if (s->config_stage < 2) {
    if (!s->config_stage) snprintf(s->dictionary, sizeof(s->dictionary), "%s", line);
    else if (s->dictionary[0] != '/') {
      char path[PATH_SIZE];
      int n = snprintf(path, sizeof(path), "%s/%s", line, s->dictionary);
      if (n < 0 || (size_t)n >= sizeof(path)) { spell_fail(e, "dictionary path too long"); return; }
      strcpy(s->dictionary, path);
    }
    s->config_stage++;
    return;
  }
  if (s->pending < 0) { spell_fail(e, "unexpected checker response"); return; }
  spell_word * w = &s->cache[s->pending];
  if (!*line) {
    if (!w->result) { spell_fail(e, "incomplete checker response"); return; }
    s->pending = -1;
    s->redraw = true;
    if (s->pending_add) {
      s->pending_add = false;
      s->adding = false;
      if (!spell_saved(s)) { spell_fail(e, "dictionary was not saved"); return; }
      for (int i = 0; i < SPELL_CACHE_SIZE; i++) s->cache[i].result = 0;
      set_status(e, "saved %s to personal dictionary", s->word);
    } else if (s->adding && !strcmp(w->word, s->word)) {
      w->result = 0;
    }
    if (s->choosing && !strcmp(w->word, s->word)) spell_show_choices(e);
    return;
  }
  if (line[0] == '*' || line[0] == '+' || line[0] == '-') w->result = 1;
  else if (line[0] == '&' || line[0] == '?' || line[0] == '#') {
    w->result = 2;
    char * choices = strchr(line, ':');
    free(w->suggestions);
    w->suggestions = choices ? _dup(choices + 1) : NULL;
  } else spell_fail(e, "invalid checker response");
}

// Pump partial reads and writes; one outstanding word makes reply ownership explicit.
static void spell_service(edit_state * e, bool schedule) {
  spell_state * s = &e->spell;
  if (!s->pid) return;
  if (s->send.len > s->sent) {
    ssize_t n = write(s->input, s->send.data + s->sent, s->send.len - s->sent);
    if (n > 0) s->sent += (size_t)n;
    else if (n < 0 && errno != EAGAIN && errno != EINTR)
      { spell_fail(e, "checker pipe closed"); return; }
    if (s->sent == s->send.len) s->sent = s->send.len = 0;
  }
  for (;;) {
    ssize_t n = read(s->output, s->reply + s->received, sizeof(s->reply) - 1 - s->received);
    if (n == 0) { spell_fail(e, "Aspell exited"); return; }
    if (n < 0) {
      if (errno == EAGAIN || errno == EINTR) break;
      { spell_fail(e, "checker read failed"); return; }
    }
    s->received += (size_t)n;
    s->reply[s->received] = 0;
    char * end;
    while ((end = memchr(s->reply, '\n', s->received))) {
      size_t used = (size_t)(end - s->reply) + 1;
      *end = 0;
      spell_reply(e, s->reply);
      if (!s->pid) return;
      memmove(s->reply, s->reply + used, s->received - used);
      s->received -= used;
    }
    if (s->received == sizeof(s->reply) - 1) { spell_fail(e, "checker reply too long"); return; }
  }
  if ((!s->header || s->config_stage < 2 || s->pending >= 0) && now_ms() - s->started_ms > 5000)
    { spell_fail(e, "checker timed out"); return; }
  if (!schedule || s->config_stage < 2 || s->pending >= 0 || s->send.len || !s->cache) return;
  for (int i = 0; i < SPELL_CACHE_SIZE; i++) {
    int slot = (s->next + i) % SPELL_CACHE_SIZE;
    spell_word * w = &s->cache[slot];
    bool requested = (s->choosing || s->adding) && w->word && !strcmp(w->word, s->word);
    if (!w->word || w->result || (!requested && w->seen != s->frame)) continue;
    if ((s->choosing || s->adding) && !requested) continue;
    s->pending = slot;
    s->next = (slot + 1) % SPELL_CACHE_SIZE;
    s->started_ms = now_ms();
    s->pending_add = s->adding;
    if (s->pending_add) out_f(&s->send, "*%s\n#\n", w->word);
    out_f(&s->send, "^%s\n", w->word);
    break;
  }
}

// Decode letters as UTF-8 code points so punctuation never joins unrelated words.
static size_t spell_letter(const char * text, size_t len) {
  wchar_t c;
  mbstate_t state = {0};
  size_t n = mbrtowc(&c, text, len, &state);
  return n && n <= len && (iswalpha(c) || (c >= 0x300 && c <= 0x36f)) ? n : 0;
}

// Return a complete word at or following offset, retaining UTF-8 byte positions.
static size_t spell_token(const char * line, size_t len, size_t * offset, size_t * end) {
  size_t i = *offset;
  while (i < len && !spell_letter(line + i, len - i) &&
         !isdigit((unsigned char)line[i]) && line[i] != '_') i++;
  size_t start = i;
  bool technical = false;
  while (i < len) {
    size_t bytes = spell_letter(line + i, len - i);
    if (bytes) i += bytes;
    else if (isdigit((unsigned char)line[i]) || line[i] == '_') technical = true, i++;
    else {
      size_t apostrophe = line[i] == '\'' ? 1 :
        i + 2 < len && !memcmp(line + i, "\xe2\x80\x99", 3) ? 3 : 0;
      if (!apostrophe || i == start || i + apostrophe >= len ||
          !spell_letter(line + i + apostrophe, len - i - apostrophe)) break;
      i += apostrophe;
    }
  }
  *offset = i > start ? i : start < len ? start + 1 : len;
  *end = i;
  return technical ? len : start;
}

// Test a whole prose word and its surrounding token, excluding language delimiters.
static bool spell_prose_word(const char * line, grammar_span * spans, int count,
                              size_t start, size_t end) {
  if (start >= end || end - start >= SPELL_WORD_SIZE) return false;
  for (int i = 0; i < count; i++) {
    if (spans[i].end <= start) continue;
    if (spans[i].start > start || !(spans[i].attr & GRAMMAR_ATTR_SPELL)) return false;
    int first = i, last = i;
    while (first && spans[first-1].end == spans[first].start &&
           (spans[first-1].attr & GRAMMAR_ATTR_SPELL)) first--;
    while (last + 1 < count && spans[last].end == spans[last+1].start &&
           (spans[last+1].attr & GRAMMAR_ATTR_SPELL)) last++;
    if (end > spans[last].end) return false;
    size_t left = start, right = end;
    while (left > spans[first].start && !isspace((unsigned char)line[left-1]) &&
           !strchr("\"'`<>()[]{}", line[left-1])) left--;
    while (right < spans[last].end && !isspace((unsigned char)line[right]) &&
           !strchr("\"'`<>()[]{}", line[right])) right++;
    for (size_t j = left; j < right; j++)
      if (line[j] == '/' || line[j] == '\\' || line[j] == '@' || line[j] == '_') return false;
    return true;
  }
  return false;
}

static void render_base_sgr(edit_state * e, output * o) {
  if (e->raw) out_f(o, "\x1b[0;%sm", BASE_SGR);
  else out_s(o, "\x1b[0m");
}

static void render_span_sgr(edit_state * e, output * o, const char * sgr,
                            const char * tint, int attr) {
  if (e->raw) {
    out_f(o, "\x1b[0;%s", BASE_SGR);
    if (attr & GRAMMAR_ATTR_BOLD) out_s(o, ";1");
    if (attr & GRAMMAR_ATTR_ITALIC) out_s(o, ";3");
    if (attr & GRAMMAR_ATTR_UNDERLINE) out_s(o, ";4;58;2;235;85;85");
    else if (attr & SCORE_MARK_ATTR) out_s(o, ";4");
    if (sgr != NULL) out_f(o, ";%s", sgr);
    if (tint != NULL) out_f(o, ";%s", tint);
    out_s(o, "m");
    return;
  }

  const char * sep = "";
  out_s(o, "\x1b[");
  if (attr & GRAMMAR_ATTR_BOLD) {
    out_s(o, "1");
    sep = ";";
  }
  if (attr & GRAMMAR_ATTR_ITALIC) {
    out_f(o, "%s3", sep);
    sep = ";";
  }
  if (attr & (GRAMMAR_ATTR_UNDERLINE | SCORE_MARK_ATTR)) {
    out_f(o, "%s%s", sep, attr & GRAMMAR_ATTR_UNDERLINE ? "4;58;2;235;85;85" : "4");
    sep = ";";
  }
  if (sgr != NULL) {
    out_f(o, "%s%s", sep, sgr);
    sep = ";";
  }
  if (tint != NULL) out_f(o, "%s%s", sep, tint);
  out_s(o, "m");
}

static size_t render_buffer_line(edit_state * e, output * o, buffer * b, pane * p,
                               size_t * pos, size_t skip, size_t limit) {
  size_t row_start = *pos;
  size_t start = p->wrap ? line_start(b, row_start) : row_start;
  size_t read = next_line(b, start);
  size_t end = read;
  if (end > start && buffer_at(b, end - 1) == '\n') end--;
  if (b->kind == BUFFER_FIND) end = line_end(b, start);
  size_t n = end - start;
  bool full, newline;
  size_t row_end = p->wrap ? visual_row_end(e, p, row_start, limit, &full, &newline) : buffer_len(b);
  if (!b->render_text || b->render_start != start) {
    free(b->render_text);
    free(b->render_spans);
    b->render_text = malloc(n + 1);
    b->render_spans = NULL;
    b->render_n_spans = 0;
    b->render_highlighted = false;
    b->render_start = start;
    b->render_end = end;
    b->render_next = read;
    if (b->render_text) {
      for (size_t i = 0; i < n; i++) b->render_text[i] = buffer_at(b, start + i);
      b->render_text[n] = 0;
    }
  }
  char * line = b->render_text;
#ifdef EDIT_COMPLETION
  const char *chat_color = b->chat ? chat_style(b->chat, start) : NULL;
#endif
  const char ** search_sgrs = search_highlight_active(e) ? calloc(n ? n : 1, sizeof(*search_sgrs)) : NULL;
  if (!line || (search_highlight_active(e) && !search_sgrs)) {
    free(search_sgrs);
    *pos = p->wrap ? row_end : read;
    return 0;
  }

  buffer * review = NULL;
  review_row * selected = NULL;
  review_row * review_line = NULL;
  for (int r = 0; r < e->n_buffers; r++) {
    buffer * candidate = &e->buffers[r];
    if (candidate->kind == BUFFER_REVIEW && (candidate == b ||
        (b->comments_visible && candidate->review_source == (int) (b - e->buffers)))) review = candidate;
  }
  if (review && review->n_review) {
    selected = &review->review[review->review_selected];
    if (b == review)
      for (int r = 0; r < b->n_review && b->review[r].offset <= start; r++) review_line = &b->review[r];
  }

  const char * run_color = NULL;
  if (b->kind == BUFFER_RUN) {
    if (start < b->run_header_end) run_color = "38;2;155;170;195";
    else if (!e->run_pid && read == buffer_len(b) && starts_with(line, "exit "))
      run_color = !strcmp(line, "exit 0") ? "38;2;145;225;160" : "38;2;235;145;145";
  }
  if (!run_color && !b->chat && !b->render_highlighted && e->has_grammar && b->kind != BUFFER_FIND && b->kind != BUFFER_REVIEW && b->kind != BUFFER_LIST) {
    if (e->grammar.is_default) grammar_state(&e->grammar, syntax_before(b, start));
    b->render_spans = malloc((n ? n : 1) * sizeof(*b->render_spans));
    if (b->render_spans) {
      int count = grammar_highlight(&e->grammar, b->path, line, n, b->render_spans, n < INT_MAX ? (int)n : INT_MAX);
      b->render_n_spans = count > 0 ? count : 0;
      if (!b->render_n_spans) free(b->render_spans), b->render_spans = NULL;
      else {
        grammar_span * compact = realloc(b->render_spans, (size_t)b->render_n_spans * sizeof(*compact));
        if (compact) b->render_spans = compact;
      }
      b->render_highlighted = true;
    }
  }
  grammar_span * spans = b->render_spans;
  int n_spans = b->render_n_spans;
  int span = 0;
  int last_span = n_spans;
  while (span < last_span) {
    int mid = span + (last_span - span) / 2;
    if (spans[mid].end <= row_start - start) span = mid + 1;
    else last_span = mid;
  }
  const char * color = NULL, * tint = NULL;
  int attr = 0;

  size_t basename = b->kind == BUFFER_LIST ? (size_t)(file_name(line) - line) : 0;
  if (search_sgrs) paint_search(e, line, n, start, search_sgrs);

  size_t col = 0;
  size_t shown = 0;
  size_t i = row_start - start;
  size_t word_start = 0, word_end = 0;
  bool misspelled = false;
  if (p->wrap) col = visual_col(e, b, start, row_start);
  for (; i < n && start + i < row_end && shown < limit;) {
    track_atom * deleted = deleted_at(b, start + i);
    if (deleted != NULL) {
      render_span_sgr(e, o, selected && selected->anchor == start + i ?
                       DELETE_SGR ";48;2;76;66;35" : DELETE_SGR, NULL, 0);
      size_t ghost_limit = p->wrap && limit > 0 ? limit - 1 : limit;
      for (size_t d = 0; d < deleted->len && shown < ghost_limit; d++, shown++)
        out_add(o, deleted->text + d, 1);
      render_base_sgr(e, o);
      if (shown >= limit) break;
    }
    while (span < n_spans && i >= spans[span].end)
      span++;
    char c = line[i];
    size_t bytes = utf8_len_at(b, start + i, start + n);
    size_t width = char_width(e, b, start + i, col);
    if (col + width <= skip) {
      col += width;
      i += bytes;
      continue;
    }
    const char * sgr = NULL;
    const char * shade = search_sgrs && search_sgrs[i] ? NULL : score_tint(b, start + i, start + i + bytes);
    bool marked = region_byte(p, start + i);
    int new_attr = 0;
    if (marked && !shade) sgr = REGION_SGR;
    else if (search_sgrs && search_sgrs[i] != NULL) sgr = search_sgrs[i];
#ifdef EDIT_COMPLETION
    else if (chat_color) sgr = chat_color;
#endif
    else if (review_line) {
      int style = review_line->style;
      sgr = (style == REVIEW_HEAD || style == REVIEW_COMMENT_HEAD) ?
        (review_line == selected ? "48;2;48;48;52;38;2;120;210;245" : "38;2;120;210;245") :
        style == REVIEW_META ? "38;2;150;155;165" : style == REVIEW_ADD ? "38;2;145;225;160" :
        style == REVIEW_DELETE ? "9;38;2;235;145;145" : style == REVIEW_COMMENT ? "38;2;235;205;120" : NULL;
    }
    else if (selected && selected->section && start + i >= selected->anchor && start + i < selected->end)
      sgr = COMMENT_ACTIVE_SGR;
    else if (suggested_byte(b, start + i)) sgr = CHANGE_SGR;
    else if (!selected && comment_byte(b, start + i, p->cursor) == 2) sgr = COMMENT_ACTIVE_SGR;
    else if (comment_byte(b, start + i, p->cursor) != 0) sgr = COMMENT_SGR;
    else if (b->kind == BUFFER_LIST) {
      if (line[0] == 'D') sgr = "38;2;235;145;145";
      else if (i < basename) sgr = "38;2;150;155;165";
      else if (n > 2 && line[2] == '*') sgr = "38;2;120;210;245";
      if (p->cursor >= start && p->cursor < read) shade = "48;2;58;62;70";
    }
    else if (b->kind == BUFFER_FIND) {
      bool dir = b->find_group_columns ? col < (size_t) b->find_dir_width * b->find_group_columns :
        n && line[n - 1] == '/';
      sgr = dir ? "38;2;110;195;240" : "38;2;224;224;224";
    }
    else if (run_color && !b->highlighting_off) sgr = run_color;
    else if (!b->highlighting_off && span < n_spans && i >= spans[span].start) {
      sgr = spans[span].sgr;
      new_attr = spans[span].attr & (GRAMMAR_ATTR_BOLD | GRAMMAR_ATTR_ITALIC);
    }
    if (e->spell.live && !e->spell.failed && !b->spelling_off &&
        (b->kind == BUFFER_FILE || b->kind == BUFFER_SCRATCH)) {
      if (i >= word_end) {
        size_t offset = i;
        // Recover the full word when a wrapped row begins inside it.
        while (offset) {
          size_t prev = utf8_prev_pos(b, start + offset) - start;
          if (!spell_letter(line + prev, n - prev) && !isdigit((unsigned char)line[prev]) &&
              line[prev] != '_' && line[prev] != '\'' &&
              !(offset - prev == 3 && !memcmp(line + prev, "\xe2\x80\x99", 3))) break;
          offset = prev;
        }
        word_start = spell_token(line, n, &offset, &word_end);
        misspelled = false;
        if (spell_prose_word(line, spans, n_spans, word_start, word_end)) {
          spell_word * w = spell_lookup(e, line + word_start, word_end - word_start);
          if (w) {
            misspelled = w->result == 2;
            if (now_ms() - b->edited_ms >= 250) {
              w->seen = e->spell.frame;
              if (!w->result) spell_start(e);
            }
          }
        }
        pane * active = active_pane(e);
        if (b->edited_ms && b->spelling_editing && pane_buffer(e, active) == b &&
            b->spelling_end >= start + word_start && b->spelling_start <= start + word_end &&
            active->cursor >= start + word_start && active->cursor <= start + word_end) {
          b->spelling_start = start + word_start;
          b->spelling_end = start + word_end;
          misspelled = false;
        }
      }
      if (misspelled && i >= word_start && i < word_end) new_attr |= GRAMMAR_ATTR_UNDERLINE;
    }
    if (marked && shade) new_attr |= SCORE_MARK_ATTR;
    if (sgr != color || shade != tint || new_attr != attr) {
      if (e->raw) {
        if (sgr || shade || new_attr) render_span_sgr(e, o, sgr, shade, new_attr);
        else render_base_sgr(e, o);
      } else {
        if (color || tint || attr) render_base_sgr(e, o);
        if (sgr || shade || new_attr) render_span_sgr(e, o, sgr, shade, new_attr);
      }
      color = sgr;
      tint = shade;
      attr = new_attr;
    }

    size_t j = (skip > col) ? skip - col : 0;
    if (c == '\t')
      for (; j < width && shown < limit; j++, shown++) out_s(o, " ");
    else if (shown < limit) {
      if ((unsigned char) c < 32) out_s(o, " ");
      else out_add(o, line + i, bytes);
      shown++;
    }
    col += width;
    i += bytes;
  }
  const char * newline_tint = i == n && shown < limit && end < read &&
    (!p->wrap || end < row_end) ? score_tint(b, end, end + 1) : NULL;
  if (newline_tint) {
    // Give a scored newline one cell at the end of its display row.
    render_span_sgr(e, o, NULL, newline_tint, region_byte(p, end) ? SCORE_MARK_ATTR : 0);
    out_s(o, " ");
    shown++;
    tint = newline_tint;
  } else if (n == 0 && start < buffer_len(b) && region_byte(p, start)) {
    // Show a selected empty line across the pane.
    render_span_sgr(e, o, REGION_SGR, NULL, 0);
    while (shown < limit) out_s(o, " "), shown++;
    color = REGION_SGR;
  }
  if (color || tint || attr) render_base_sgr(e, o);
  *pos = p->wrap ? row_end : read;
  free(search_sgrs);
  return shown;
}

static void render_line(edit_state * e, output * o, size_t * pos) {
  size_t limit = (size_t) e->cols;
  render_buffer_line(e, o, active_buffer(e), active_pane(e), pos,
                     active_pane(e)->left_col, limit);
}

static int pane_position_row(edit_state * e, pane * p, size_t target, int body_rows) {
  buffer * b = pane_buffer(e, p);
  size_t row_pos = p->top;
  int cy = 0;
  if (target < row_pos) return 0;
  if (p->wrap) {
    size_t width = pane_wrap_width(e, p);
    while (row_pos < target && cy < body_rows) {
      bool full;
      bool newline;
      size_t next = visual_row_end(e, p, row_pos, width, &full, &newline);
      if (next <= row_pos || ! visual_row_before_cursor(next, target, full, newline)) break;
      row_pos = next;
      cy++;
    }
    return (cy >= body_rows) ? body_rows - 1 : cy;
  }
  while (row_pos < target && cy < body_rows) {
    if (buffer_at(b, row_pos) == '\n') cy++;
    row_pos++;
  }
  return (cy >= body_rows) ? body_rows - 1 : cy;
}

static int pane_cursor_row(edit_state * e, pane * p, int body_rows) {
  return pane_position_row(e, p, p->wrap ? wrapped_cursor(p) : p->cursor, body_rows);
}

static size_t pane_cursor_col(edit_state * e, pane * p) {
  buffer * b = pane_buffer(e, p);
  size_t cx = visual_col(e, b, line_start(b, p->cursor), p->cursor);
  int cols = pane_cols(e, (int) (p - e->panes));
  size_t limit = cols > 0 ? (size_t) cols - 1 : 0;
  if (p->wrap) {
    size_t width = pane_wrap_width(e, p);
    size_t row = visual_row_at_cursor(e, p, width);
    cx = visual_row_column(e, b, row, p->cursor);
    return (cx > limit) ? limit : cx;
  }
  if (cx < p->left_col) return 0;
  cx -= p->left_col;
  return (cx > limit) ? limit : cx;
}

static void modeline_pos(output * o, buffer * b, pane * p,
                          size_t * used, size_t limit) {
  size_t line;
  size_t col;
  char s[48];
  pos_line_col(b, p->cursor, &line, &col);
  snprintf(s, sizeof(s), " %zu:%zu", line, col);
  out_clip(o, s, used, limit);
}

static void footer_line(edit_state * e, output * o, int cols);

static void render_footer(edit_state * e, output * o, int cols) {
  footer_line(e, o, cols);
}

static void comment_prompt_position(edit_state * e, int cols, size_t * first,
                                    int * row, size_t * col) {
  size_t width = (size_t) cols;
  size_t cursor = strlen("comment: ");
  for (size_t i = 0; i < e->comment_pos; i++)
    if (((unsigned char) e->comment[i] & 0xc0) != 0x80) cursor++;
  size_t cursor_row = cursor / width;
  *first = cursor_row > 0 ? cursor_row - 1 : 0;
  *row = (int) (cursor_row - *first);
  *col = cursor % width;
}

static void render_comment_prompt(edit_state * e, output * o, int cols, bool snapshot) {
  const char * label = "comment: ";
  size_t label_len = strlen(label);
  size_t width = (size_t) cols;
  size_t first;
  int cursor_row;
  size_t cursor_col;
  comment_prompt_position(e, cols, &first, &cursor_row, &cursor_col);
  output text = {0};
  out_s(&text, label);
  out_add(&text, e->comment, e->comment_len);
  size_t selected_start = label_len + (e->prompt_mark < e->comment_pos ? e->prompt_mark : e->comment_pos);
  size_t selected_end = label_len + (e->prompt_mark > e->comment_pos ? e->prompt_mark : e->comment_pos);
  size_t at = 0;
  for (size_t col = 0; col < first * width && at < text.len; col++) {
    at++;
    while (at < text.len && ((unsigned char) text.data[at] & 0xc0) == 0x80) at++;
  }
  for (int row = 0; row < 2; row++) {
    size_t used = 0;
    bool reversed = false;
    while (used < width && at < text.len) {
      if (snapshot && row == cursor_row && used == cursor_col) out_s(o, "|");
      size_t end = at + 1;
      while (end < text.len && ((unsigned char) text.data[end] & 0xc0) == 0x80) end++;
      bool selected = !snapshot && e->prompt_mark_active && e->prompt_mark_text == e->comment &&
        at >= selected_start && at < selected_end;
      if (selected != reversed) {
        out_s(o, selected ? "\x1b[7m" : "\x1b[27m");
        reversed = selected;
      }
      out_add(o, text.data + at, end - at);
      at = end;
      used++;
    }
    if (reversed) out_s(o, "\x1b[27m");
    if (snapshot && row == cursor_row && used == cursor_col) out_s(o, "|");
    if (! snapshot) while (used++ < width) out_s(o, " ");
    if (row == 0) out_s(o, "\r\n");
  }
  free(text.data);
}

static const char * file_name(const char * path) {
  const char * slash = strrchr(path, '/');
  return slash ? slash + 1 : path;
}

static bool active_prompt_slot(edit_state * e, prompt_slot * s) {
  if (e->command_prompt) {
    *s = (prompt_slot){"M-x ", e->command, &e->command_len,
                       &e->command_pos, sizeof(e->command)};
    return true;
  }
  if (e->comment_prompt) {
    *s = (prompt_slot){"comment: ", e->comment, &e->comment_len,
                       &e->comment_pos, sizeof(e->comment)};
    return true;
  }
  if (e->debug_note_prompt) {
    *s = (prompt_slot){"debug note: ", e->debug_note, &e->debug_note_len,
                       &e->debug_note_pos, sizeof(e->debug_note)};
    return true;
  }
  if (e->switch_default >= 0) {
    *s = (prompt_slot){"Switch to buffer: ", e->find_path, &e->find_len, &e->find_pos, sizeof(e->find_path)};
    return true;
  }
  if (e->find_prompt && active_buffer(e)->kind != BUFFER_FIND) {
    *s = (prompt_slot){e->chat_save_as ? "save chat as: " : "find file: ", e->find_path, &e->find_len,
                       &e->find_pos, sizeof(e->find_path)};
    return true;
  }
  if (e->run_prompt) {
    *s = (prompt_slot){"run: ", e->run_cmd, &e->run_len,
                       &e->run_pos, sizeof(e->run_cmd)};
    return true;
  }
  if (e->input_prompt) {
    const char * label = e->input_prompt == INPUT_ALIGN ? "Align regexp: " :
                         e->input_prompt == INPUT_VARIABLE ? "Variable name: " :
                         e->input_prompt == INPUT_C_FORMAT ? "C format [%d]: " : "goto line: ";
    *s = (prompt_slot){label, e->input_text, &e->input_len,
                       &e->input_pos, sizeof(e->input_text)};
    return true;
  }
  if (e->search_prompt) {
    *s = (prompt_slot){e->search_reverse ? "rsearch: " : "search: ", e->search,
                       &e->search_len, &e->search_pos, sizeof(e->search)};
    return true;
  }
  if (e->replace_phase == REPLACE_SEARCH) {
    *s = (prompt_slot){"replace: ", e->search, &e->search_len,
                       &e->search_pos, sizeof(e->search)};
    return true;
  }
  if (e->replace_phase == REPLACE_WITH) {
    *s = (prompt_slot){"with: ", e->replace, &e->replace_len,
                       &e->replace_pos, sizeof(e->replace)};
    return true;
  }
  return false;
}

static bool prompt_footer_cursor(edit_state * e) {
  prompt_slot s;
  return e->footer[0] == '\0' && active_prompt_slot(e, &s) &&
    (e->command_prompt || e->chat_save_as || e->switch_default >= 0 || strncmp(e->status, s.label, strlen(s.label)) == 0);
}

// Scroll prompt text enough to keep its cursor before the help hint.
static size_t prompt_footer_start(prompt_slot * s, int cols) {
  size_t limit = (size_t) cols;
  size_t fixed = strlen(s->label) + strlen(HELP_HINT) + 1;
  size_t width = limit > fixed ? limit - fixed : 0;
  size_t first = *s->pos;
  while (first > 0 && width-- > 0) {
    first--;
    while (first > 0 && ((unsigned char) s->text[first] & 0xc0) == 0x80) first--;
  }
  return first;
}

static size_t prompt_footer_cursor_col(edit_state * e, int cols) {
  prompt_slot s;
  if (! active_prompt_slot(e, &s)) return 0;
  if (*s.pos > *s.len) *s.pos = *s.len;
  size_t msg = strlen(s.label);
  for (size_t i = prompt_footer_start(&s, cols); i < *s.pos; i++)
    if (((unsigned char) s.text[i] & 0xc0) != 0x80) msg++;
  size_t limit = (size_t) cols;
  size_t hint = strlen(HELP_HINT);
  size_t max = (limit > hint + 1) ? limit - hint - 1 : 0;
  return msg < max ? msg : max;
}

static void footer_line(edit_state * e, output * o, int cols) {
  const char * msg = e->footer[0] ? e->footer : e->status;
  char scored_msg[sizeof(e->status) + 48];
  buffer * b = active_buffer(e);
  if (b->n_scores && !status_busy(e)) {
    pane * p = active_pane(e);
    size_t pos = p->cursor, len = buffer_len(b);
    if (p->wrap && pos && p->wrap_end == pos) pos = utf8_prev_pos(b, pos);
    const score_token * token = pos < len ? score_at(b, pos, pos + utf8_len_at(b, pos, len)) : NULL;
    if (token) {
      char detail[40];
      if (token->probability < 0) snprintf(detail, sizeof(detail), "token probability unavailable");
      else snprintf(detail, sizeof(detail), "token probability %.4g%%", 100 * token->probability);
      if (strcmp(msg, DEFAULT_STATUS)) snprintf(scored_msg, sizeof(scored_msg), "%s  |  %s", msg, detail);
      else snprintf(scored_msg, sizeof(scored_msg), "%s", detail);
      msg = scored_msg;
    }
  }
  size_t used = 0;
  size_t limit = (size_t) cols;
  size_t hint = strlen(HELP_HINT);
  bool cursor = prompt_footer_cursor(e);
  size_t cursor_col = cursor ? prompt_footer_cursor_col(e, cols) : SIZE_MAX;
  if (limit <= hint) {
    out_clip(o, HELP_HINT, &used, limit);
    return;
  }
  if (cursor) {
    prompt_slot s;
    active_prompt_slot(e, &s);
    if (*s.pos > *s.len) *s.pos = *s.len;
    size_t rs = 0;
    size_t re = 0;
    bool region = prompt_region_range(e, &s, &rs, &re);
    size_t first = prompt_footer_start(&s, cols);
    for (const char * p = s.label; *p && used < limit - hint; p++, used++) {
      if (! e->raw && used == cursor_col) out_s(o, "|");
      out_add(o, p, 1);
    }
    for (size_t i = first; i < *s.len && used < limit - hint; used++) {
      if (! e->raw && used == cursor_col) out_s(o, "|");
      if (region && (i == rs || (i == first && rs < first && re > first))) out_s(o, "\x1b[7m");
      size_t end = i + 1;
      while (end < *s.len && ((unsigned char) s.text[end] & 0xc0) == 0x80) end++;
      out_add(o, s.text + i, end - i);
      if (region && end == re) out_s(o, "\x1b[27m");
      i = end;
    }
    if (region) out_s(o, "\x1b[27m");
  } else out_clip(o, msg, &used, limit - hint);
  while (used < limit - hint) {
    if (! e->raw && used == cursor_col) out_s(o, "|");
    out_s(o, " ");
    used++;
  }
  out_clip(o, HELP_HINT, &used, limit);
}

static void render_modeline(edit_state * e, output * o, pane * p,
                            bool active, int cols) {
  buffer * b = pane_buffer(e, p);
  size_t status_cols = (size_t) cols;
  size_t used = 0;
  out_clip(o, file_name(b->path), &used, status_cols);
  modeline_pos(o, b, p, &used, status_cols);
  if (b->dirty) out_clip(o, " *", &used, status_cols);
  if (b->kind == BUFFER_RUN && e->run_pid) out_clip(o, " Running", &used, status_cols);
  if (b->suggested) out_clip(o, " Suggested", &used, status_cols);
  if (read_only_buffer(b)) out_clip(o, " RO", &used, status_cols);
  if (p->wrap) out_clip(o, p->wrap == 2 ? " WordWrap" : " Wrap", &used, status_cols);
  if (active && e->n_panes > 1) out_clip(o, " >", &used, status_cols);
  while (used++ < status_cols) out_s(o, " ");
}

static void render_layout_dividers(edit_state * e, output * o, int node, pane_rect r) {
  layout_node * n = &e->layout_nodes[node];
  if (n->split == LAYOUT_LEAF) return;
  pane_rect a;
  pane_rect b;
  split_rect(n, r, &a, &b);
  if (n->split == LAYOUT_COLS)
    for (int row = r.row; row < r.row + r.rows; row++)
      out_f(o, "\x1b[%d;%dH%s", row + 1, a.col + a.cols + 1, PANE_DIVIDER);
  render_layout_dividers(e, o, n->first, a);
  render_layout_dividers(e, o, n->second, b);
}

static void text_line_col(const char * text, size_t len, size_t pos,
                          size_t * line, size_t * col) {
  *line = *col = 1;
  for (size_t i = 0; i < pos && i < len; i++) {
    if (text[i] == '\n') (*line)++, *col = 1;
    else (*col)++;
  }
}

static void review_add_row(review_row ** rows, int * n, int style, size_t anchor,
                           const char * fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int len = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  if (len < 0) return;
  char * text = malloc((size_t) len + 1);
  if (text == NULL) return;
  review_row * grown = realloc(*rows, (size_t) (*n + 1) * sizeof(**rows));
  if (grown == NULL) {
    free(text);
    return;
  }
  *rows = grown;
  va_start(ap, fmt);
  vsnprintf(text, (size_t) len + 1, fmt, ap);
  va_end(ap);
  (*rows)[*n] = (review_row){.text = text, .style = style, .anchor = anchor};
  (*n)++;
}

static void review_text_rows(review_row ** rows, int * n, int style, size_t anchor,
                             const char * prefix, output * text) {
  if (text->len == 0) return;
  size_t start = 0;
  while (start <= text->len) {
    size_t end = start;
    while (end < text->len && text->data[end] != '\n') end++;
    review_add_row(rows, n, style, anchor, "%s%.*s", prefix,
                   (int) (end - start), text->data + start);
    if (end == text->len) break;
    start = end + 1;
  }
}

static size_t track_original_pos(buffer * b, size_t target) {
  size_t original = 0;
  size_t visible = 0;
  for (int i = 0; i < b->n_atoms; i++) {
    track_atom * a = &b->atoms[i];
    if (a->kind == TRACK_DELETE) {
      original += a->len;
      continue;
    }
    if (target <= visible + a->len)
      return original + (a->kind == TRACK_SAME ? target - visible : 0);
    visible += a->len;
    if (a->kind == TRACK_SAME) original += a->len;
  }
  return original;
}

static int build_review(buffer * b, review_row ** rows) {
  int n = 0;
  int section = 0;
  size_t original = 0;
  size_t proposed = 0;
  review_add_row(rows, &n, REVIEW_HEAD, 0, "# Suggested Changes - %s", file_name(b->path));
  review_add_row(rows, &n, REVIEW_PLAIN, 0, "");
  for (int i = 0; i < b->n_atoms;) {
    track_atom * a = &b->atoms[i];
    if (a->kind == TRACK_SAME) {
      original += a->len;
      proposed += a->len;
      i++;
      continue;
    }
    size_t original_start = original;
    size_t proposed_start = proposed;
    output deleted = {0};
    output added = {0};
    while (i < b->n_atoms && b->atoms[i].kind != TRACK_SAME) {
      a = &b->atoms[i++];
      if (a->kind == TRACK_DELETE) out_add(&deleted, a->text, a->len), original += a->len;
      else out_add(&added, a->text, a->len), proposed += a->len;
    }
    size_t ol1, oc1, ol2, oc2, pl1, pc1, pl2, pc2;
    text_line_col(b->base, b->base_len, original_start, &ol1, &oc1);
    text_line_col(b->base, b->base_len, original, &ol2, &oc2);
    char * current = buffer_text(b, &(size_t){0});
    size_t current_len = buffer_len(b);
    text_line_col(current, current_len, proposed_start, &pl1, &pc1);
    text_line_col(current, current_len, proposed, &pl2, &pc2);
    free(current);
    int first = n;
    const char * kind = deleted.len && added.len ? "Replace" : deleted.len ? "Delete" : "Add";
    review_add_row(rows, &n, REVIEW_HEAD, proposed_start, "## %d. %s", ++section, kind);
    review_add_row(rows, &n, REVIEW_META, proposed_start,
                   "- Original: %zu:%zu-%zu:%zu", ol1, oc1, ol2, oc2);
    review_add_row(rows, &n, REVIEW_META, proposed_start,
                   "- Proposed: %zu:%zu-%zu:%zu", pl1, pc1, pl2, pc2);
    if (deleted.len) {
      review_add_row(rows, &n, REVIEW_DELETE, proposed_start, "### Deleted");
      review_text_rows(rows, &n, REVIEW_DELETE, proposed_start, "- ", &deleted);
    }
    if (added.len) {
      review_add_row(rows, &n, REVIEW_ADD, proposed_start, "### Added");
      review_text_rows(rows, &n, REVIEW_ADD, proposed_start, "+ ", &added);
    }
    review_add_row(rows, &n, REVIEW_PLAIN, proposed_start, "");
    for (int row = first; row < n; row++) {
      (*rows)[row].section = section;
      (*rows)[row].end = proposed;
    }
    free(deleted.data);
    free(added.data);
  }
  for (int i = 0; i < b->n_comments; i++) {
    edit_comment * c = &b->comments[i];
    output selected = {0};
    size_t selected_end = c->end < buffer_len(b) ? c->end : buffer_len(b);
    for (size_t pos = c->start; pos < selected_end; pos++) {
      char byte = buffer_at(b, pos);
      out_add(&selected, &byte, 1);
    }
    size_t pl1, pc1, pl2, pc2;
    size_t original_start = track_original_pos(b, c->start);
    size_t original_end = track_original_pos(b, c->end);
    size_t ol1, oc1, ol2, oc2;
    text_line_col(b->base, b->base_len, original_start, &ol1, &oc1);
    text_line_col(b->base, b->base_len, original_end, &ol2, &oc2);
    pos_line_col(b, c->start, &pl1, &pc1);
    pos_line_col(b, c->end, &pl2, &pc2);
    int first = n;
    review_add_row(rows, &n, REVIEW_COMMENT_HEAD, c->start, "## %d. Comment", ++section);
    review_add_row(rows, &n, REVIEW_META, c->start,
                   "- Original: %zu:%zu-%zu:%zu", ol1, oc1, ol2, oc2);
    review_add_row(rows, &n, REVIEW_META, c->start,
                   "- Proposed: %zu:%zu-%zu:%zu", pl1, pc1, pl2, pc2);
    review_add_row(rows, &n, REVIEW_COMMENT, c->start, "### Selected");
    review_text_rows(rows, &n, REVIEW_COMMENT, c->start, "> ", &selected);
    review_add_row(rows, &n, REVIEW_COMMENT, c->start, "### Comment");
    review_add_row(rows, &n, REVIEW_COMMENT, c->start, "> %s", c->text);
    review_add_row(rows, &n, REVIEW_PLAIN, c->start, "");
    for (int row = first; row < n; row++) {
      (*rows)[row].section = section;
      (*rows)[row].end = c->end;
    }
    free(selected.data);
  }
  return n;
}

static int buffer_replace_text(buffer * b, const char * text, size_t len);

static void sync_review(edit_state * e) {
  int review = review_buffer(e);
  int source = active_pane(e)->buffer;
  bool focused = active_buffer(e)->kind == BUFFER_REVIEW;
  if (focused) source = active_buffer(e)->review_source;
  if (active_buffer(e)->chat && review >= 0) source = e->buffers[review].review_source;
  if (source < 0 || source >= e->n_buffers || !e->buffers[source].suggested ||
      !e->buffers[source].comments_visible) {
    if (review < 0) return;
    int owner = e->buffers[review].review_source;
    if (owner >= 0 && owner < e->n_buffers && e->buffers[owner].suggested &&
        e->buffers[owner].comments_visible) return;
    for (int i = e->n_panes - 1; i >= 0; i--) if (e->panes[i].buffer == review) {
      int active = e->active_pane;
      if (e->n_panes == 1) {
        switch_to_buffer(e, owner >= 0 && owner < e->n_buffers ? owner : ensure_scratch(e));
      } else {
        e->active_pane = i;
        cmd_close_pane(e, 0);
        e->active_pane = active == i ? e->active_pane : active - (active > i);
      }
    }
    return;
  }
  review = prepare_review(e, review, source);
  if (review < 0) return;
  buffer *doc = &e->buffers[source], *b = &e->buffers[review];
  int doc_pane = -1, review_pane = -1;
  for (int i = 0; i < e->n_panes; i++) {
    if (e->panes[i].buffer == source) doc_pane = i;
    if (e->panes[i].buffer == review) review_pane = i;
  }
  if (focused) review_pane = e->active_pane;
  else if (active_pane(e)->buffer == source) doc_pane = e->active_pane;
  if (review_pane < 0 && active_pane(e)->buffer == source) {
    int count = e->n_panes;
    split_pane(e, LAYOUT_COLS);
    if (count == e->n_panes) return;
    doc_pane = e->active_pane;
    review_pane = doc_pane + 1;
    e->panes[review_pane] = (pane){.buffer = review, .wrap = 1, .preferred_col = SIZE_MAX};
  }
  bool rebuilt = b->review_selected < 0 || !b->n_review || b->review_version != doc->review_version;
  if (rebuilt) {
    review_row * rows = NULL;
    int count = build_review(doc, &rows);
    output text = {0};
    for (int i = 0; i < count; i++) {
      rows[i].offset = text.len;
      out_f(&text, "%s\n", rows[i].text);
    }
    buffer_replace_text(b, text.data, text.len);
    for (int i = 0; i < e->n_panes; i++) if (e->panes[i].buffer == review) {
      e->panes[i].cursor = e->panes[i].top = 0;
      e->panes[i].preferred_col = SIZE_MAX;
      e->panes[i].mark_active = false;
    }
    free(text.data);
    for (int i = 0; i < b->n_review; i++) free(b->review[i].text);
    free(b->review);
    b->review = rows;
    b->n_review = count;
    b->review_version = doc->review_version;
  }
  review_row * rows = b->review;
  int count = b->n_review;
  if (count == 0) return;
  pane * rp = review_pane >= 0 ? &e->panes[review_pane] : NULL;
  pane * dp = doc_pane >= 0 ? &e->panes[doc_pane] : NULL;
  if (rp && rp->cursor > buffer_len(b)) rp->cursor = buffer_len(b);
  int selected = -1;
  size_t best = SIZE_MAX;
  size_t cursor = dp ? dp->cursor : doc->cursor;
  int section = 0;
  if (focused && rp) {
    for (int i = 0; i < count && rows[i].offset <= rp->cursor; i++) section = rows[i].section;
  }
  for (int i = 0; i < count; i++) {
    review_row * row = &rows[i];
    if (!row->section || (row->style != REVIEW_HEAD && row->style != REVIEW_COMMENT_HEAD)) continue;
    if (focused) {
      if (row->section == section) selected = i;
    } else {
      size_t last = row->end > row->anchor ? utf8_prev_pos(doc, row->end) : row->anchor;
      size_t distance = cursor < row->anchor ? row->anchor - cursor : cursor > last ? cursor - last : 0;
      if (distance < best || (distance == best && row->style == REVIEW_COMMENT_HEAD &&
          selected >= 0 && rows[selected].style != REVIEW_COMMENT_HEAD)) selected = i, best = distance;
    }
  }
  if (selected < 0) selected = 0;
  review_row * row = &rows[selected];
  if (focused && selected != b->review_selected) {
    doc->cursor = row->anchor;
    if (dp) dp->cursor = row->anchor, dp->preferred_col = SIZE_MAX;
  }
  bool selected_changed = rebuilt || selected != b->review_selected;
  b->review_selected = selected;
  if (!dp || !rp) return;
  if (!focused) {
    rp->cursor = row->offset;
    rp->preferred_col = SIZE_MAX;
    if (selected_changed) rp->top = row->offset;
    ensure_pane_visible(e, dp, pane_body_rows(e, doc_pane));
    ensure_pane_visible(e, rp, pane_body_rows(e, review_pane));
    return;
  }
  ensure_pane_visible(e, rp, pane_body_rows(e, review_pane));
  int screen_row = pane_position_row(e, rp, row->offset, pane_body_rows(e, review_pane));
  dp->top = line_start(doc, dp->cursor);
  for (int i = 0; i < screen_row && dp->top > 0; i++)
    dp->top = dp->wrap ? visual_row_prev(e, dp, dp->top, pane_wrap_width(e, dp)) :
      prev_line(doc, dp->top);
  ensure_pane_visible(e, dp, pane_body_rows(e, doc_pane));
}

void render(edit_state * e) {
  int previous_rows = e->rows;
  int previous_cols = e->cols;
  get_window_size(e);
  int previous_panes = e->n_panes;
  sync_review(e);
  output o = {0};
  pane_rect rects[PANE_MAX];
  size_t pos[PANE_MAX];
  int cursor_row = 0;
  size_t cursor_col = 0;

  pane_rects(e, rects);
  if (e->review_expand_pending && e->n_panes > previous_panes) {
    out_s(&o, "\x1b]777;review-open\x07");
    e->review_expand_pending = false;
  }
  out_f(&o, "\x1b[?25l\x1b[H\x1b[%sm", BASE_SGR);
  // Clear the previous layout after resizing.
  if (e->rows != previous_rows || e->cols != previous_cols) out_s(&o, "\x1b[2J");

  for (int i = 0; i < e->n_panes; i++) {
    pane * p = &e->panes[i];
    int body_rows = pane_body_rows(e, i);
    ensure_pane_visible(e, p, body_rows);
    pos[i] = p->top;
    if (i == e->active_pane) {
      cursor_row = rects[i].row + pane_cursor_row(e, p, body_rows);
      cursor_col = (size_t) rects[i].col + pane_cursor_col(e, p);
    }
  }

  for (int i = 0; i < e->n_panes; i++) {
    pane * p = &e->panes[i];
    buffer * b = pane_buffer(e, p);
    int body_rows = pane_body_rows(e, i);
    size_t limit = rects[i].cols > 0 ? (size_t) rects[i].cols : 1;
    for (int row = 0; row < body_rows; row++) {
      out_f(&o, "\x1b[%d;%dH", rects[i].row + row + 1, rects[i].col + 1);
      size_t shown = 0;
      if (pos[i] < buffer_len(b))
        shown = render_buffer_line(e, &o, b, p, &pos[i], p->left_col, limit);
      while (shown++ < limit) out_s(&o, " ");
    }
    out_f(&o, "\x1b[%d;%dH\x1b[7m", rects[i].row + body_rows + 1, rects[i].col + 1);
    render_modeline(e, &o, p, i == e->active_pane, rects[i].cols);
    out_f(&o, "\x1b[0m\x1b[%sm", BASE_SGR);
  }

  int prompt_rows = e->comment_prompt ? 2 : 1;
  pane_rect root = {0, 0, (e->rows > prompt_rows) ? e->rows - prompt_rows : 1, e->cols};
  render_layout_dividers(e, &o, e->layout_root, root);
  out_f(&o, "\x1b[%d;1H\x1b[K\x1b[90m", e->rows - prompt_rows + 1);
  if (e->comment_prompt) render_comment_prompt(e, &o, e->cols, false);
  else render_footer(e, &o, e->cols);
  out_f(&o, "\x1b[0m\x1b[%sm", BASE_SGR);
  if (e->comment_prompt) {
    size_t first;
    int row;
    size_t col;
    comment_prompt_position(e, e->cols, &first, &row, &col);
    out_f(&o, "\x1b[%d;%zuH\x1b[?25h", e->rows - 1 + row, col + 1);
  } else if (prompt_footer_cursor(e))
    out_f(&o, "\x1b[%d;%zuH\x1b[?25h", e->rows, prompt_footer_cursor_col(e, e->cols) + 1);
  else out_f(&o, "\x1b[%d;%zuH\x1b[?25h", cursor_row + 1, cursor_col + 1);

  debug_log_render(e, &o);
  terminal_write(o.data, o.len);
  free(o.data);
}

static void snapshot_line(edit_state * e, output * o, buffer * b, pane * p, size_t * pos,
                          size_t skip, int cursor_row, size_t cursor_col, int row) {
  size_t limit = (size_t) e->cols;
  size_t row_start = *pos;
  bool full, newline;
  size_t row_end = p->wrap ? visual_row_end(e, p, row_start, limit, &full, &newline) : buffer_len(b);
  size_t col = p->wrap ? visual_col(e, b, line_start(b, row_start), row_start) : 0;
  size_t shown = 0;
  while ((*pos < row_end) && (buffer_at(b, *pos) != '\n') &&
         (b->kind != BUFFER_FIND || buffer_at(b, *pos) != '\t') &&
         shown < limit) {
    char c = buffer_at(b, *pos);
    size_t bytes = utf8_len_at(b, *pos, buffer_len(b));
    size_t width = char_width(e, b, *pos, col);
    if (col + width <= skip) {
      *pos += bytes;
      col += width;
      continue;
    }
    if ((row == cursor_row) && (shown == cursor_col)) out_s(o, "|");
    size_t i = (skip > col) ? skip - col : 0;
    if (c == '\t')
      for (; i < width && shown < limit; i++, shown++) out_s(o, i == 0 ? ">" : ".");
    else if (shown < limit) {
      if (c == ' ') out_s(o, ".");
      else if ((unsigned char) c < 32) out_s(o, "?");
      else for (size_t k = 0; k < bytes; k++) out_add(o, &(char){buffer_at(b, *pos + k)}, 1);
      shown++;
    }
    *pos += bytes;
    col += width;
  }
  if ((row == cursor_row) && (shown == cursor_col)) out_s(o, "|");
  if (! p->wrap)
    while ((*pos < buffer_len(b)) && (buffer_at(b, *pos) != '\n')) (*pos)++;
  if (p->wrap) *pos = row_end;
  else if ((*pos < buffer_len(b)) && (buffer_at(b, *pos) == '\n')) (*pos)++;
}

static void snapshot_cell(edit_state * e, output * o, buffer * b, size_t * pos,
                          pane * p, size_t skip, int cursor_row, size_t cursor_col,
                          int row, int cols) {
  size_t limit = cols > 0 ? (size_t) cols : 1;
  size_t row_start = *pos;
  bool full, newline;
  size_t row_end = p->wrap ? visual_row_end(e, p, row_start, limit, &full, &newline) : buffer_len(b);
  size_t col = p->wrap ? visual_col(e, b, line_start(b, row_start), row_start) : 0;
  size_t shown = 0;
  while ((*pos < row_end) && (buffer_at(b, *pos) != '\n') &&
         (b->kind != BUFFER_FIND || buffer_at(b, *pos) != '\t') && shown < limit) {
    char c = buffer_at(b, *pos);
    size_t bytes = utf8_len_at(b, *pos, buffer_len(b));
    size_t width = char_width(e, b, *pos, col);
    if (col + width <= skip) {
      *pos += bytes;
      col += width;
      continue;
    }
    if ((row == cursor_row) && (shown == cursor_col) && shown < limit) {
      out_s(o, "|");
      shown++;
    }
    size_t j = (skip > col) ? skip - col : 0;
    if (c == '\t')
      for (; j < width && shown < limit; j++, shown++) out_s(o, j == 0 ? ">" : ".");
    else if (shown < limit) {
      if (c == ' ') out_s(o, ".");
      else if ((unsigned char) c < 32) out_s(o, "?");
      else for (size_t k = 0; k < bytes; k++) out_add(o, &(char){buffer_at(b, *pos + k)}, 1);
      shown++;
    }
    *pos += bytes;
    col += width;
  }
  if ((row == cursor_row) && (shown == cursor_col) && shown < limit) {
    out_s(o, "|");
    shown++;
  }
  while (shown++ < limit) out_s(o, " ");
  if (! p->wrap)
    while ((*pos < buffer_len(b)) && (buffer_at(b, *pos) != '\n')) (*pos)++;
  if (p->wrap) *pos = row_end;
  else if ((*pos < buffer_len(b)) && (buffer_at(b, *pos) == '\n')) (*pos)++;
}

static void snapshot_modeline(edit_state * e, output * o, pane * p,
                              bool active, int cols) {
  buffer * b = pane_buffer(e, p);
  size_t limit = cols > 0 ? (size_t) cols : SIZE_MAX;
  size_t used = 0;
  out_clip(o, file_name(b->path), &used, limit);
  if (b->dirty) out_clip(o, "*", &used, limit);
  if (read_only_buffer(b)) out_clip(o, " RO", &used, limit);
  if (p->wrap) out_clip(o, p->wrap == 2 ? " WordWrap" : " Wrap", &used, limit);
  modeline_pos(o, b, p, &used, limit);
  if (active && e->n_panes > 1) out_clip(o, ">", &used, limit);
  if (cols > 1) while (used++ < limit) out_s(o, " ");
}

static void snapshot_keymap(edit_state * e, output * o) {
  if (e->comment_prompt) {
    render_comment_prompt(e, o, e->cols, true);
    return;
  }
  footer_line(e, o, e->cols);
  out_s(o, "\n");
}

static bool layout_divider_at(edit_state * e, int node, pane_rect r, int row, int col) {
  layout_node * n = &e->layout_nodes[node];
  if (n->split == LAYOUT_LEAF) return false;
  pane_rect a;
  pane_rect b;
  split_rect(n, r, &a, &b);
  if (n->split == LAYOUT_COLS && row >= r.row && row < r.row + r.rows &&
      col == a.col + a.cols)
    return true;
  return layout_divider_at(e, n->first, a, row, col) ||
    layout_divider_at(e, n->second, b, row, col);
}

static int snapshot_pane_at(pane_rect rects[PANE_MAX], int n, int row, int min_col) {
  int best = -1;
  for (int i = 0; i < n; i++)
    if (row >= rects[i].row && row < rects[i].row + rects[i].rows &&
        rects[i].col >= min_col && (best < 0 || rects[i].col < rects[best].col))
      best = i;
  return best;
}

static void build_snapshot(edit_state * e, output * o) {
  sync_review(e);
  pane_rect rects[PANE_MAX];
  size_t pos[PANE_MAX];
  int cy[PANE_MAX];
  size_t cx[PANE_MAX];
  int prompt_rows = e->comment_prompt ? 2 : 1;
  int area_rows = (e->rows > prompt_rows) ? e->rows - prompt_rows : 1;
  pane_rect root = {0, 0, area_rows, e->cols};

  pane_rects(e, rects);
  for (int i = 0; i < e->n_panes; i++) {
    pane * p = &e->panes[i];
    int body_rows = pane_body_rows(e, i);
    ensure_pane_visible(e, p, body_rows);
    pos[i] = p->top;
    cy[i] = pane_cursor_row(e, p, body_rows);
    cx[i] = pane_cursor_col(e, p);
  }

  for (int row = 0; row < area_rows; row++) {
    int col = 0;
    while (true) {
      int i = snapshot_pane_at(rects, e->n_panes, row, col);
      if (i < 0) break;
      pane * p = &e->panes[i];
      buffer * b = pane_buffer(e, p);
      int local_row = row - rects[i].row;
      int body_rows = pane_body_rows(e, i);
      bool full = rects[i].col == 0 && rects[i].cols == e->cols;

      if (local_row < body_rows) {
        if (full) {
          if (pos[i] < buffer_len(b))
            snapshot_line(e, o, b, p, &pos[i], p->left_col, cy[i], cx[i], local_row);
          else if (local_row == cy[i] && cx[i] == 0) out_s(o, "|");
        } else snapshot_cell(e, o, b, &pos[i], p, p->left_col,
                             cy[i], cx[i], local_row, rects[i].cols);
      } else snapshot_modeline(e, o, p, e->n_panes > 1 && i == e->active_pane,
                               full ? 0 : rects[i].cols);

      int sep_col = rects[i].col + rects[i].cols;
      if (! full && layout_divider_at(e, e->layout_root, root, row, sep_col))
        out_s(o, PANE_DIVIDER);
      col = rects[i].col + rects[i].cols;
    }
    out_s(o, "\n");
  }
  snapshot_keymap(e, o);
}

static void render_snapshot(edit_state * e) {
  output o = {0};
  build_snapshot(e, &o);
  fwrite(o.data, 1, o.len, stdout);
  free(o.data);
}

static void debug_log_state(edit_state * e, const char * label) {
  if (e->debug_log == NULL) return;
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  size_t line;
  size_t col;
  pos_line_col(b, p->cursor, &line, &col);
  fprintf(e->debug_log,
          "state %s active=%d panes=%d layout=%d cursor=%zu line=%zu col=%zu top=%zu preferred=%zu prefix=%d search=%d dirty=%d len=%zu status=%s\n",
          label, e->active_pane, e->n_panes, e->layout, p->cursor, line, col,
          p->top, p->preferred_col, e->prefix, e->search_prompt, b->dirty,
          buffer_len(b), e->status);
  for (int i = 0; i < e->n_panes; i++)
    fprintf(e->debug_log, "pane %d buffer=%d cursor=%zu top=%zu preferred=%zu\n",
            i, e->panes[i].buffer, e->panes[i].cursor, e->panes[i].top,
            e->panes[i].preferred_col);
}

static void debug_log_render(edit_state * e, output * o) {
  if (e->debug_log == NULL) return;
  output snap = {0};
  build_snapshot(e, &snap);
  fprintf(e->debug_log,
          "\nrender event=%u time_ms=%lld rows=%d cols=%d layout=%d active=%d\nansi_hex=",
          ++e->debug_event, now_ms(), e->rows, e->cols, e->layout, e->active_pane);
  for (size_t i = 0; i < o->len; i++)
    fprintf(e->debug_log, "%02x%s", (unsigned char) o->data[i],
            (i + 1 == o->len) ? "" : " ");
  fprintf(e->debug_log, "\nsnapshot:\n%.*s", (int) snap.len, snap.data ? snap.data : "");
  fprintf(e->debug_log, "end_render\n");
  free(snap.data);
  fflush(e->debug_log);
}

static void debug_log_key(edit_state * e, key_event * ev, const char * when) {
  if (e->debug_log == NULL) return;
  char name[32];
  output hex = {0};
  key_text(ev->key, name, sizeof(name));
  out_hex(&hex, ev->raw, (size_t) ev->n_raw);
  fprintf(e->debug_log,
          "\nkey event=%u %s start_ms=%lld end_ms=%lld kind=%s key=%s raw=%s\n",
          ++e->debug_event, when, ev->start_ms, ev->end_ms, ev->kind, name,
          hex.data ? hex.data : "");
  free(hex.data);
}

static void debug_log_env(edit_state * e, const char * name) {
  const char * value = getenv(name);
  fprintf(e->debug_log, "env %s=%s\n", name, value ? value : "");
}

static int debug_start(edit_state * e, const char * path) {
  const char * override = getenv("EDIT_DEBUG_LOG");
  if (override != NULL && override[0] != '\0') {
    if (snprintf(e->debug_path, sizeof(e->debug_path), "%s", override) >= (int) sizeof(e->debug_path))
      return set_status(e, "debug path too long"), -1;
  }
  else {
    time_t t = time(NULL);
    struct tm * tm = localtime(&t);
    snprintf(e->debug_path, sizeof(e->debug_path),
             "logs/debug-%04d%02d%02d-%02d%02d%02d-%d.log",
             tm ? tm->tm_year + 1900 : 0, tm ? tm->tm_mon + 1 : 0,
             tm ? tm->tm_mday : 0, tm ? tm->tm_hour : 0, tm ? tm->tm_min : 0,
             tm ? tm->tm_sec : 0, (int) getpid());
  }
  e->debug_log = fopen(e->debug_path, "w");
  if (e->debug_log == NULL) return set_status(e, "debug log failed"), -1;

  char cwd[PATH_SIZE];
  if (getcwd(cwd, sizeof(cwd)) == NULL) snprintf(cwd, sizeof(cwd), "?");
  fprintf(e->debug_log, "edit debug recording\npid=%d\ncwd=%s\nfile=%s\nlog=%s\n",
          (int) getpid(), cwd, path, e->debug_path);
  fprintf(e->debug_log, "termios saved iflag=%lu oflag=%lu cflag=%lu lflag=%lu\n",
          (unsigned long) e->saved_termios.c_iflag, (unsigned long) e->saved_termios.c_oflag,
          (unsigned long) e->saved_termios.c_cflag, (unsigned long) e->saved_termios.c_lflag);
  fprintf(e->debug_log, "termios raw iflag=%lu oflag=%lu cflag=%lu lflag=%lu\n",
          (unsigned long) e->raw_termios.c_iflag, (unsigned long) e->raw_termios.c_oflag,
          (unsigned long) e->raw_termios.c_cflag, (unsigned long) e->raw_termios.c_lflag);
  debug_log_env(e, "TERM");
  debug_log_env(e, "COLORTERM");
  debug_log_env(e, "LANG");
  debug_log_env(e, "LC_CTYPE");
  debug_log_env(e, "SHELL");
  debug_log_env(e, "EDIT_GRAMMAR");
  debug_log_env(e, "EDIT_TAB_WIDTH");
  debug_log_env(e, "PATH");
  e->debug_recording = true;
  e->debug_event = 0;
  set_status(e, "debug recording; Esc stops");
  debug_log_state(e, "start");
  fflush(e->debug_log);
  return 0;
}

static void debug_stop_prompt(edit_state * e) {
  if (e->debug_log == NULL) return;
  e->debug_recording = false;
  e->debug_note_prompt = true;
  e->prompt_overflow = NULL;
  e->debug_note_len = 0;
  e->debug_note_pos = 0;
  e->debug_note[0] = '\0';
  clear_prompt_mark(e);
  set_status(e, "debug note: ");
}

static bool prompt_edit(edit_state * e, prompt_slot * s, int key);

static const char * debug_note_key(edit_state * e, key_event * ev) {
  if (ev->key == KEY_ENTER && e->prompt_overflow == e->debug_note)
    return set_footer(e, "input too long; edit or cancel"), "debug-note-too-long";
  if (ev->key == KEY_ENTER) {
    fprintf(e->debug_log, "action=debug-note-saved\nnote=%s\nend_debug\n", e->debug_note);
    fclose(e->debug_log);
    e->debug_log = NULL;
    e->debug_note_prompt = false;
    clear_prompt_mark(e);
    set_status(e, "debug saved %s", e->debug_path);
    return "debug-note-saved";
  }
  prompt_slot s = {"debug note: ", e->debug_note, &e->debug_note_len,
                   &e->debug_note_pos, sizeof(e->debug_note)};
  prompt_edit(e, &s, ev->key);
  set_status(e, "debug note: %s", e->debug_note);
  return "debug-note";
}

static bool repeatable_meta(int key) {
  return key == KEY_META('b') || key == KEY_META('f') || key == KEY_META('n') ||
    key == KEY_META('p') || key == KEY_META('v') || key == KEY_META('<') ||
    key == KEY_META('>');
}

static int meta_repeat_key(edit_state * e, key_event * ev, int key) {
  if (key >= 32 && key < 127 && e->meta_repeat_key == KEY_META(key) &&
      ev->start_ms - e->meta_repeat_ms <= META_REPEAT_MS)
    return e->meta_repeat_key;
  return key;
}

static void remember_meta_repeat(edit_state * e, int key, long long ms) {
  if (repeatable_meta(key)) {
    e->meta_repeat_key = key;
    e->meta_repeat_ms = ms;
  } else if (key != -1) e->meta_repeat_key = 0;
}

static void render_color_snapshot(edit_state * e) {
  sync_review(e);
  ensure_visible(e);
  output o = {0};
  size_t pos = active_pane(e)->top;
  int body_rows = (e->rows > 1) ? e->rows - 1 : 1;
  for (int row = 0; row < body_rows; row++) {
    if (pos < buffer_len(active_buffer(e))) render_line(e, &o, &pos);
    out_s(&o, "\n");
  }
  fwrite(o.data, 1, o.len, stdout);
  free(o.data);
}

static int cli_render(const char * size, const char * path) {
  edit_state e;
  init_state(&e);
  e.n_buffers = 1;
  e.n_panes = 1;
  e.panes[0].buffer = 0;
  e.panes[0].cursor = 0;
  e.panes[0].preferred_col = SIZE_MAX;
  if (sscanf(size, "%d:%d", &e.rows, &e.cols) != 2 || e.rows < 2 || e.cols < 1)
    return fprintf(stderr, "edit: bad render size\n"), 1;
  if (buffer_load(&e.buffers[0], path) != 0)
    return fprintf(stderr, "edit: open failed\n"), 1;
  e.panes[0].wrap = default_wrap(path);
  buffer_resume_edits(&e.buffers[0]);
  render_snapshot(&e);
  buffers_free(&e);
  return 0;
}

static int cli_render_color(const char * size, const char * path) {
  edit_state e;
  init_state(&e);
  e.n_buffers = 1;
  e.n_panes = 1;
  e.panes[0].buffer = 0;
  e.panes[0].cursor = 0;
  e.panes[0].preferred_col = SIZE_MAX;
  if (sscanf(size, "%d:%d", &e.rows, &e.cols) != 2 || e.rows < 2 || e.cols < 1)
    return fprintf(stderr, "edit: bad render size\n"), 1;
  load_grammar(&e);
  if (buffer_load(&e.buffers[0], path) != 0)
    return fprintf(stderr, "edit: open failed\n"), 1;
  e.panes[0].wrap = default_wrap(path);
  buffer_resume_edits(&e.buffers[0]);
  render_color_snapshot(&e);
  buffers_free(&e);
  return 0;
}

static int cli_render_at(const char * size, const char * point, const char * path) {
  edit_state e;
  init_state(&e);
  e.n_buffers = 1;
  e.n_panes = 1;
  e.panes[0].buffer = 0;
  e.panes[0].cursor = 0;
  e.panes[0].preferred_col = SIZE_MAX;
  if (sscanf(size, "%d:%d", &e.rows, &e.cols) != 2 || e.rows < 2 || e.cols < 1)
    return fprintf(stderr, "edit: bad render size\n"), 1;
  if (buffer_load(&e.buffers[0], path) != 0)
    return fprintf(stderr, "edit: open failed\n"), 1;
  e.panes[0].wrap = default_wrap(path);
  buffer_resume_edits(&e.buffers[0]);

  size_t pos;
  if (parse_point(point, &pos, &e.buffers[0]) != 0) {
    buffer_free(&e.buffers[0]);
    return fprintf(stderr, "edit: bad point\n"), 1;
  }
  e.panes[0].cursor = pos;
  render_snapshot(&e);
  buffers_free(&e);
  return 0;
}

static int key_name(char c) {
  if (c == '\n') return KEY_ENTER;
  if (c == '\t') return KEY_CTRL('i');
  if (c == '@') return KEY_CTRL(' ');
  if (c == 'b') return KEY_CTRL('b');
  if (c == 'f') return KEY_CTRL('f');
  if (c == 'p') return KEY_CTRL('p');
  if (c == 'n') return KEY_CTRL('n');
  if (c == 'a') return KEY_CTRL('a');
  if (c == 'e') return KEY_CTRL('e');
  if (c == 'd') return KEY_CTRL('d');
  if (c == 'h') return KEY_CTRL('h');
  if (c == 'l') return KEY_CTRL('l');
  if (c == 'g') return KEY_CTRL('g');
  if (c == 'q') return KEY_CTRL('q');
  if (c == 'r') return KEY_CTRL('r');
  if (c == 's') return KEY_CTRL('s');
  if (c == 'v') return KEY_CTRL('v');
  if (c == 'B') return KEY_META('b');
  if (c == 'F') return KEY_META('f');
  if (c == 'N') return KEY_META('n');
  if (c == 'P') return KEY_META('p');
  if (c == 'Q') return KEY_META('q');
  if (c == 'V') return KEY_META('v');
  if (c == 'D') return KEY_META('d');
  if (c == '%') return KEY_META('%');
  if (c == '<') return KEY_META('<');
  if (c == '>') return KEY_META('>');
  if (c == 'x') return KEY_CTRL('x');
  if (c == 'C') return KEY_CTRL('c');
  if (c == '/') return KEY_CTRL('_');
  if (c == '_') return KEY_CTRL('_');
  return (unsigned char) c;
}

static int cli_render_keys(const char * size, const char * keys, const char * path) {
  edit_state e;
  init_state(&e);
  e.n_buffers = 1;
  e.n_panes = 1;
  e.panes[0].buffer = 0;
  e.panes[0].cursor = 0;
  e.panes[0].preferred_col = SIZE_MAX;
  if (sscanf(size, "%d:%d", &e.rows, &e.cols) != 2 || e.rows < 2 || e.cols < 1)
    return fprintf(stderr, "edit: bad render size\n"), 1;
  if (buffer_load(&e.buffers[0], path) != 0)
    return fprintf(stderr, "edit: open failed\n"), 1;
  e.panes[0].wrap = default_wrap(path);
  buffer_resume_edits(&e.buffers[0]);

  for (size_t i = 0; keys[i] != '\0'; i++)
    dispatch(&e, e.prefix == KEY_CTRL('c') ? (unsigned char) keys[i] : key_name(keys[i]));
  render_snapshot(&e);
  kill_ring_free(&e);
  buffers_free(&e);
  return 0;
}

static int cli_render_keys_color(const char * size, const char * keys, const char * path) {
  edit_state e;
  init_state(&e);
  e.n_buffers = 1;
  e.n_panes = 1;
  e.panes[0].buffer = 0;
  e.panes[0].cursor = 0;
  e.panes[0].preferred_col = SIZE_MAX;
  if (sscanf(size, "%d:%d", &e.rows, &e.cols) != 2 || e.rows < 2 || e.cols < 1)
    return fprintf(stderr, "edit: bad render size\n"), 1;
  load_grammar(&e);
  if (buffer_load(&e.buffers[0], path) != 0)
    return fprintf(stderr, "edit: open failed\n"), 1;
  e.panes[0].wrap = default_wrap(path);
  buffer_resume_edits(&e.buffers[0]);

  for (size_t i = 0; keys[i] != '\0'; i++)
    dispatch(&e, e.prefix == KEY_CTRL('c') ? (unsigned char) keys[i] : key_name(keys[i]));
  render_color_snapshot(&e);
  kill_ring_free(&e);
  buffers_free(&e);
  return 0;
}

static int cmd_left(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  if (b->kind == BUFFER_FIND && p->cursor > 0 && p->cursor == line_start(b, p->cursor))
    p->cursor = line_end(b, prev_line(b, p->cursor));
  else if (p->cursor > 0) p->cursor = utf8_prev_pos(b, p->cursor);
  p->preferred_col = SIZE_MAX;
  (void) key;
  return 0;
}

static int cmd_right(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  if (b->kind == BUFFER_FIND && p->cursor == line_end(b, p->cursor))
    p->cursor = next_line(b, p->cursor);
  else if (p->cursor < buffer_len(b)) p->cursor = utf8_next_pos(b, p->cursor);
  p->preferred_col = SIZE_MAX;
  (void) key;
  return 0;
}

static int cmd_up(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  if (p->wrap) {
    size_t width = pane_wrap_width(e, p);
    size_t row = visual_row_at_cursor(e, p, width);
    if (p->preferred_col == SIZE_MAX)
      p->preferred_col = visual_row_column(e, b, row, p->cursor);
    p->wrap_end = 0;
    p->cursor = visual_row_column_pos(e, p, visual_row_prev(e, p, row, width),
                                      p->preferred_col);
    scroll_line_move(e, -1);
    (void) key;
    return 0;
  }
  size_t current = line_start(b, p->cursor);
  if (p->preferred_col == SIZE_MAX) p->preferred_col = visual_col(e, b, current, p->cursor);
  size_t prev = prev_line(b, p->cursor);
  p->cursor = visual_column_pos(e, b, prev, p->preferred_col);
  scroll_line_move(e, -1);
  (void) key;
  return 0;
}

static int cmd_down(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  if (p->wrap) {
    size_t width = pane_wrap_width(e, p);
    size_t row = visual_row_at_cursor(e, p, width);
    if (p->preferred_col == SIZE_MAX)
      p->preferred_col = visual_row_column(e, b, row, p->cursor);
    p->wrap_end = 0;
    size_t next = visual_row_next(e, p, row, width);
    if (next > row) p->cursor = visual_row_column_pos(e, p, next, p->preferred_col);
    scroll_line_move(e, 1);
    (void) key;
    return 0;
  }
  size_t current = line_start(b, p->cursor);
  if (p->preferred_col == SIZE_MAX) p->preferred_col = visual_col(e, b, current, p->cursor);
  size_t next = next_line(b, p->cursor);
  p->cursor = visual_column_pos(e, b, next, p->preferred_col);
  scroll_line_move(e, 1);
  (void) key;
  return 0;
}

static int cmd_page_down(edit_state * e, int key) {
  int n = pane_body_rows(e, e->active_pane);
  for (int i = 0; i < n; i++) cmd_down(e, key);
  return 0;
}

static int cmd_page_up(edit_state * e, int key) {
  int n = pane_body_rows(e, e->active_pane);
  for (int i = 0; i < n; i++) cmd_up(e, key);
  return 0;
}

static int cmd_down_10(edit_state * e, int key) {
  for (int i = 0; i < 10; i++) cmd_down(e, key);
  return 0;
}

static int cmd_up_10(edit_state * e, int key) {
  for (int i = 0; i < 10; i++) cmd_up(e, key);
  return 0;
}

static int cmd_file_start(edit_state * e, int key) {
  pane * p = active_pane(e);
  p->cursor = 0;
  p->top = 0;
  p->recenter = 0;
  p->left_col = 0;
  p->preferred_col = SIZE_MAX;
  (void) key;
  return 0;
}

static int cmd_file_end(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  p->cursor = buffer_len(b);
  p->top = line_start(b, p->cursor);
  p->recenter = 0;
  p->preferred_col = SIZE_MAX;
  (void) key;
  return 0;
}

static bool word_byte(buffer * b, size_t pos) {
  char s[2] = {0};
  int start = -1;
  int end = -1;
  if (pos >= buffer_len(b)) return false;
  s[0] = buffer_at(b, pos);
  match("{.}[ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789]",
        s, &start, &end);
  return start == 0 && end == 1;
}

static bool camel_boundary(buffer * b, size_t pos) {
  if (pos == 0 || pos >= buffer_len(b)) return false;
  unsigned char a = (unsigned char) buffer_at(b, pos - 1);
  unsigned char c = (unsigned char) buffer_at(b, pos);
  return word_byte(b, pos - 1) && word_byte(b, pos) && islower(a) && isupper(c);
}

static size_t word_forward(buffer * b, size_t pos) {
  while (pos < buffer_len(b) && ! word_byte(b, pos)) pos++;
  if (pos < buffer_len(b)) pos++;
  while (pos < buffer_len(b) && word_byte(b, pos) && ! camel_boundary(b, pos)) pos++;
  return pos;
}

static size_t word_back(buffer * b, size_t pos) {
  size_t original = pos;
  while (pos > 0 && ! word_byte(b, pos - 1)) pos--;
  while (pos > 0 && word_byte(b, pos - 1)) {
    if (pos != original && camel_boundary(b, pos)) break;
    pos--;
  }
  return pos;
}

static int cmd_word_forward(edit_state * e, int key) {
  pane * p = active_pane(e);
  buffer * b = active_buffer(e);
  size_t end = line_end(b, p->cursor);
  p->cursor = b->kind == BUFFER_FIND && p->cursor == end ? next_line(b, p->cursor) :
    word_forward(b, p->cursor);
  if (b->kind == BUFFER_FIND && p->cursor > end && p->cursor < next_line(b, end)) p->cursor = end;
  p->preferred_col = SIZE_MAX;
  (void) key;
  return 0;
}

static int cmd_word_back(edit_state * e, int key) {
  pane * p = active_pane(e);
  buffer * b = active_buffer(e);
  p->cursor = word_back(b, p->cursor);
  if (b->kind == BUFFER_FIND && p->cursor > line_end(b, p->cursor))
    p->cursor = line_end(b, p->cursor);
  p->preferred_col = SIZE_MAX;
  (void) key;
  return 0;
}

static int cmd_recenter(edit_state * e, int key) {
  pane * p = active_pane(e);
  buffer * b = active_buffer(e);
  int body_rows = pane_body_rows(e, e->active_pane);
  int mode = p->recenter < 0 ? 0 : p->recenter % 3;
  p->recenter = mode + 1;
  int above = (mode == 0) ? body_rows / 2 : (mode == 1) ? 0 : body_rows - 1;

  size_t width = pane_wrap_width(e, p);
  p->top = p->wrap ? visual_row_at_cursor(e, p, width) : line_start(b, p->cursor);
  for (int i = 0; i < above && p->top > 0; i++)
    p->top = p->wrap ? visual_row_prev(e, p, p->top, width) : prev_line(b, p->top);
  (void) key;
  return 0;
}

static int cmd_line_start(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  p->cursor = p->wrap ? visual_row_at_cursor(e, p, pane_wrap_width(e, p)) :
    line_start(b, p->cursor);
  p->preferred_col = SIZE_MAX;
  (void) key;
  return 0;
}

static int cmd_line_end(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  if (p->wrap) {
    size_t width = pane_wrap_width(e, p);
    size_t row = visual_row_at_cursor(e, p, width);
    bool full, newline;
    size_t end = visual_row_end(e, p, row, width, &full, &newline) - newline;
    p->cursor = end;
    // Stop before the separator at a word-wrap break.
    if (p->wrap == 2 && full && end < buffer_len(b) && buffer_at(b, end) != '\n' &&
        isspace((unsigned char) buffer_at(b, end - 1))) p->cursor--;
    p->wrap_end = full && p->cursor == end ? end : 0;
  } else p->cursor = line_end(b, p->cursor);
  p->preferred_col = SIZE_MAX;
  (void) key;
  return 0;
}

// Swap adjacent UTF-8 characters in one undo group, backing up at line end.
static int cmd_transpose(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  if (read_only_buffer(b)) return set_status(e, "read only"), 0;
  size_t middle = p->cursor;
  if (middle > 0 && middle == line_end(b, middle)) middle = utf8_prev_pos(b, middle);
  if (middle == 0 || middle == buffer_len(b)) return set_status(e, "need two characters"), 0;
  size_t start = utf8_prev_pos(b, middle);
  size_t end = utf8_next_pos(b, middle);
  char text[8];
  size_t n = 0;
  for (size_t i = middle; i < end; i++) text[n++] = buffer_at(b, i);
  for (size_t i = start; i < middle; i++) text[n++] = buffer_at(b, i);
  unsigned group = ++b->history_group;
  if (edit_delete(e, start, end, group, true) != 0 ||
      edit_insert(e, start, text, n, group, true) != 0) return -1;
  p->cursor = end;
  p->preferred_col = SIZE_MAX;
  clear_mark(e);
  (void) key;
  return 0;
}

static int cmd_delete_next(edit_state * e, int key) {
  if (read_only_buffer(active_buffer(e))) return set_status(e, "read only"), 0;
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  if (p->cursor < buffer_len(b)) {
    edit_delete(e, p->cursor, utf8_next_pos(b, p->cursor), ++b->history_group, true);
    clear_mark(e);
  }
  (void) key;
  return 0;
}

static int cmd_delete_word_forward(edit_state * e, int key) {
  if (read_only_buffer(active_buffer(e))) return set_status(e, "read only"), 0;
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  size_t end = word_forward(b, p->cursor);
  if (end > p->cursor) {
    edit_delete(e, p->cursor, end, ++b->history_group, true);
    clear_mark(e);
  }
  (void) key;
  return 0;
}

static int cmd_backspace(edit_state * e, int key) {
  if (read_only_buffer(active_buffer(e))) return set_status(e, "read only"), 0;
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  if (p->cursor > 0) {
    size_t start = utf8_prev_pos(b, p->cursor);
    edit_delete(e, start, p->cursor, ++b->history_group, true);
    p->cursor = start;
    clear_mark(e);
  }
  (void) key;
  return 0;
}

static int cmd_delete_word_back(edit_state * e, int key) {
  if (read_only_buffer(active_buffer(e))) return set_status(e, "read only"), 0;
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  size_t start = word_back(b, p->cursor);
  if (start < p->cursor) {
    edit_delete(e, start, p->cursor, ++b->history_group, true);
    p->cursor = start;
    clear_mark(e);
  }
  (void) key;
  return 0;
}

static int cmd_kill_line(edit_state * e, int key) {
  if (read_only_buffer(active_buffer(e))) return action_other(e), set_status(e, "read only"), 0;
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  size_t end = line_end(b, p->cursor);
  if (end == p->cursor && end < buffer_len(b) && buffer_at(b, end) == '\n') end++;
  if (! kill_push(e, b, p->cursor, end)) return action_other(e), set_status(e, "no kill"), 0;
  edit_delete(e, p->cursor, end, ++b->history_group, true);
  clear_mark(e);
  set_status(e, "killed");
  (void) key;
  return 0;
}

static int cmd_mark(edit_state * e, int key) {
  pane * p = active_pane(e);
  p->mark = p->cursor;
  p->mark_active = true;
  p->mouse_mark = false;
  set_status(e, "mark");
  (void) key;
  return 0;
}

static int cmd_select_all(edit_state * e, int key) {
  pane * p = active_pane(e);
  p->mark = buffer_len(active_buffer(e));
  p->mark_active = true;
  p->mouse_mark = false;
  p->cursor = p->top = p->left_col = 0;
  p->preferred_col = SIZE_MAX;
  set_status(e, "selected all");
  (void) key;
  return 0;
}

// Uppercase the remainder of the next word as one undoable edit.
static int cmd_upper_word(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  if (read_only_buffer(b)) return set_status(e, "read only"), 0;
  size_t start = p->cursor;
  while (start < buffer_len(b) && ! word_byte(b, start)) start++;
  size_t end = start;
  while (end < buffer_len(b) && word_byte(b, end)) end++;
  size_t len = end - start;
  char * text = malloc(len ? len : 1);
  if (text == NULL) return -1;
  bool changed = false;
  for (size_t i = 0; i < len; i++) {
    unsigned char c = (unsigned char) buffer_at(b, start + i);
    text[i] = (char) toupper(c);
    changed |= text[i] != (char) c;
  }
  int rc = 0;
  if (changed) {
    unsigned group = ++b->history_group;
    rc = edit_delete(e, start, end, group, true);
    if (rc == 0) rc = edit_insert(e, start, text, len, group, true);
  }
  free(text);
  if (rc != 0) return rc;
  p->cursor = end;
  p->preferred_col = SIZE_MAX;
  clear_mark(e);
  (void) key;
  return 0;
}

// Ask the app-owned terminal to resize its font and grid.
static int cmd_font_size(edit_state * e, int key) {
  if (getenv("EDIT_APP") == NULL) return set_status(e, "font sizing requires Edit.app"), 0;
  int action = key == '+' || key == '=' ? 1 : key == '-' || key == '_' ? 2 : 0;
  char seq[24];
  int n = snprintf(seq, sizeof(seq), "\033[777;%dt", action);
  terminal_write(seq, (size_t) n);
  set_status(e, "font %s", action == 1 ? "larger" : action == 2 ? "smaller" : "reset");
  return 0;
}

static int cmd_cut_region(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  size_t start;
  size_t end;
  if (! region_range(p, &start, &end)) return action_other(e), set_status(e, "no region"), 0;
  kill_push(e, b, start, end);
  if (read_only_buffer(b)) {
    clear_mark(e);
    set_status(e, "copied");
    (void) key;
    return 0;
  }
  edit_delete(e, start, end, ++b->history_group, true);
  p->cursor = start;
  p->preferred_col = SIZE_MAX;
  clear_mark(e);
  set_status(e, "killed");
  (void) key;
  return 0;
}

static int cmd_copy_region(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  size_t start;
  size_t end;
  if (! region_range(p, &start, &end)) return action_other(e), set_status(e, "no region"), 0;
  kill_push(e, b, start, end);
  clear_mark(e);
  set_status(e, "copied");
  (void) key;
  return 0;
}

static int cmd_yank(edit_state * e, int key) {
  if (read_only_buffer(active_buffer(e))) return action_other(e), set_status(e, "read only"), 0;
  pane * p = active_pane(e);
  buffer * b = active_buffer(e);
  output clip = {0};
  output * k = e->n_kills > 0 ? &e->kill_ring[e->kill_head] : NULL;
  bool from_clip = clipboard_read(&clip) &&
    (k == NULL || clip.len != k->len || memcmp(clip.data, k->data, k->len) != 0);
  if (! from_clip && k == NULL) {
    free(clip.data);
    return action_other(e), set_status(e, "no kill"), 0;
  }
  output * y = from_clip ? &clip : k;
  if (edit_insert(e, p->cursor, y->data, y->len, ++b->history_group, true) == 0) {
    e->yank_start = p->cursor;
    e->yank_len = y->len;
    e->yank_index = from_clip ? -1 : e->kill_head;
    p->cursor += y->len;
  } else {
    free(clip.data);
    return action_other(e), 0;
  }
  free(clip.data);
  p->preferred_col = SIZE_MAX;
  clear_mark(e);
  e->last_action = ACTION_YANK;
  set_status(e, "yanked");
  (void) key;
  return 0;
}

static int cmd_yank_pop(edit_state * e, int key) {
  if (read_only_buffer(active_buffer(e))) return action_other(e), set_status(e, "read only"), 0;
  if (e->last_action != ACTION_YANK || e->yank_index < 0)
    return action_other(e), set_status(e, "no yank"), 0;
  if (e->n_kills < 2) return set_status(e, "no previous kill"), 0;

  pane * p = active_pane(e);
  buffer * b = active_buffer(e);
  int next = kill_ring_prev(e->yank_index);
  output * k = &e->kill_ring[next];
  unsigned group = ++b->history_group;
  edit_delete(e, e->yank_start, e->yank_start + e->yank_len, group, true);
  edit_insert(e, e->yank_start, k->data, k->len, group, true);
  p->cursor = e->yank_start + k->len;
  p->preferred_col = SIZE_MAX;
  e->yank_index = next;
  e->yank_len = k->len;
  e->last_action = ACTION_YANK;
  set_status(e, "yanked previous");
  (void) key;
  return 0;
}

static int buffer_list_key(edit_state *e, int key);

enum code_mode { TEXT, PYTHON, JS, CSS, C, CPP, BRACES, SHELL, FORTRAN };

static enum code_mode code_mode(buffer * b) {
  static const char * const extensions[][14] = {
    [PYTHON] = {"py", "pyw"}, [JS] = {"js", "jsx", "mjs", "cjs", "ts", "tsx"},
    [CSS] = {"css"}, [C] = {"c", "h"}, [CPP] = {"cpp", "cc", "cxx", "hpp", "hh", "hxx"},
    [BRACES] = {"m", "mm", "swift", "java", "go", "rs"}, [SHELL] = {"sh", "bash", "zsh"},
    [FORTRAN] = {"f90", "f95", "f03", "f08"}
  };
  if (b->kind != BUFFER_FILE || !b->path || b->chat) return TEXT;
  const char * ext = strrchr(file_name(b->path), '.');
  if (!ext) return TEXT;
  if (!strcmp(ext, ".C") || !strcmp(ext, ".H")) return CPP;
  for (int mode = PYTHON; mode <= FORTRAN; mode++)
    for (const char * const * alias = extensions[mode]; *alias; alias++)
      if (!strcasecmp(ext + 1, *alias)) return mode;
  return TEXT;
}

static size_t indent_width(edit_state * e, enum code_mode mode) {
  return mode == PYTHON ? 4 : mode == JS || mode == CSS ? 2 : (size_t)e->tab_width;
}

static size_t skip_blanks(buffer * b, size_t pos, size_t end) {
  while (pos < end && isblank((unsigned char)buffer_at(b, pos))) pos++;
  return pos;
}

// Match a whole keyword from a space-delimited list.
static bool indent_keyword(buffer * b, size_t pos, size_t end, enum code_mode mode, const char * words) {
  char token[16] = " ";
  size_t n = 1;
  while (pos < end) {
    unsigned char c = buffer_at(b, pos++);
    if (!isalnum(c) && c != '_') break;
    if (n + 2 == sizeof(token)) return false;
    token[n++] = mode == FORTRAN ? (char)tolower(c) : (char)c;
  }
  token[n++] = ' ';
  token[n] = 0;
  return n > 2 && strstr(words, token);
}

static size_t natural_indent(edit_state * e, buffer * b, enum code_mode mode,
                             size_t before, size_t after) {
  size_t len = buffer_len(b), step = indent_width(e, mode), col = 0;
  char next = after < len ? buffer_at(b, after) : ' ';
  bool closer = next && strchr(")]}", next);
  bool dedent = (mode == PYTHON && indent_keyword(b, after, len, mode, " else elif except finally ")) ||
    (mode == SHELL && indent_keyword(b, after, len, mode, " else elif fi done ")) ||
    (mode == FORTRAN && indent_keyword(b, after, len, mode, " end endif enddo else "));
  size_t depth = closer;
  bool suite = false, tail = true;
  grammar lexical = {0};
  // Walk the preceding logical statement backwards. The highlighting lexer hides
  // comments and strings, so punctuation in either cannot introduce a block.
  while (before) {
    size_t start = line_start(b, before), n = before - start;
    size_t first = skip_blanks(b, start, before);
    char * code = malloc(n + 1);
    if (!code) break;
    for (size_t i = 0; i < n; i++) code[i] = buffer_at(b, start + i);
    code[n] = 0;
    grammar_state(&lexical, syntax_before(b, start));
    grammar_advance(&lexical, b->path, code, n, NULL, code);
    while (n && isspace((unsigned char)code[n - 1])) n--;
    if (n) {
      col = visual_col(e, b, start, first);
      if (tail) {
        char c = code[n - 1];
        if (mode == PYTHON) suite = c == ':' || c == '\\';
        if (mode == SHELL || mode == FORTRAN) {
          size_t word = n - 1;
          while (word && isalpha((unsigned char)code[word - 1])) word--;
          suite = indent_keyword(b, start + word, start + n, mode, mode == SHELL ? " then do " : " then ") ||
            indent_keyword(b, first, before, mode, mode == SHELL ? " else " : " do else subroutine function program ");
        }
        tail = false;
      }
      for (size_t i = n; i-- > 0;) {
        if (code[i] && strchr(")]}", code[i])) depth++;
        if (!code[i] || !strchr("([{", code[i])) continue;
        if (depth) {
          if (--depth == 0 && closer) { free(code); return col; }
        } else {
          size_t arg = i + 1;
          while (arg < n && isblank((unsigned char)code[arg])) arg++;
          size_t indent = code[i] == '{' || arg == n ? col + step : visual_col(e, b, start, start + arg);
          free(code);
          return indent;
        }
      }
      if (!depth) {
        if (mode == PYTHON)
          dedent |= indent_keyword(b, first, before, mode, " return raise break continue pass ");
        free(code);
        break;
      }
    }
    free(code);
    if (!start) break;
    before = start - 1;
  }
  if (suite) col += step;
  return !dedent ? col : col > step ? col - step : 0;
}

// Adjust leading whitespace, preserving point in the code and grouping a split with its indent.
static int cmd_indent(edit_state * e, int key) {
  pane * p = active_pane(e);
  buffer * b = active_buffer(e);
  if (read_only_buffer(b)) return set_status(e, "read only"), 0;
  enum code_mode mode = code_mode(b);
  size_t pos = p->cursor, start = line_start(b, pos), from = start, end = line_end(b, pos);
  size_t step = indent_width(e, mode), after, target;
  bool split = key == KEY_ENTER;
  if (!mode) {
    if (key == KEY_BACKTAB) return 0;
    from = after = pos;
    target = split ? 0 : step;
  } else {
    after = skip_blanks(b, split ? pos : start, end);
    if (split) {
      from = pos;
      while (from > start && isblank((unsigned char)buffer_at(b, from - 1))) from--;
    }
    if (key == KEY_BACKTAB) {
      size_t col = visual_col(e, b, start, after);
      target = col > step ? col - step : 0;
    } else target = natural_indent(e, b, mode, split ? from : start ? start - 1 : 0, after);
    // Keep the shared prefix, including literal tabs that already fit.
    if (!split) {
      size_t col = 0;
      while (from < after) {
        size_t next = col + char_width(e, b, from, col);
        if (next > target) break;
        col = next;
        from++;
      }
      target -= col;
    }
  }
  size_t n = target + split;
  char * padding = malloc(n + 1);
  if (!padding) return 0;
  memset(padding, ' ', n);
  if (split) padding[0] = '\n';
  unsigned group = ++b->history_group;
  if (!edit_delete(e, from, after, group, true) && !edit_insert(e, from, padding, n, group, true)) {
    p->cursor = from + n + (pos > after ? pos - after : 0);
    p->preferred_col = SIZE_MAX;
    clear_mark(e);
  }
  free(padding);
  return 0;
}

static int cmd_comment_region(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  size_t a, z;
  if (read_only_buffer(b)) return set_status(e, "read only"), 0;
  if (!region_range(p, &a, &z)) return set_status(e, "select lines to comment"), 0;
  enum code_mode mode = code_mode(b);
  if (!mode) return set_status(e, "no comment syntax for this buffer"), 0;
  const char * marker = mode == PYTHON || mode == SHELL ? "# " : mode == FORTRAN ? "! " :
    mode == CSS ? "/* " : "// ";
  size_t n = strlen(marker), first = line_start(b, a), last = line_start(b, z - 1);
  size_t end = next_line(b, last), tail = buffer_len(b) - end;
  bool forward = p->cursor == z, uncomment = true;
  unsigned group = ++b->history_group;
  // Count the untouched suffix so the selected end follows changes on each line.
  for (int pass = 0; pass < 2; pass++) {
    for (size_t line = first; line < buffer_len(b) - tail; line = next_line(b, line)) {
      size_t stop = line_end(b, line), pos = skip_blanks(b, line, stop);
      while (stop > pos && isblank((unsigned char)buffer_at(b, stop - 1))) stop--;
      if (pos < stop) {
        bool marked = stop - pos >= n - 1 && buffer_at(b, pos) == marker[0] &&
          (n == 2 || buffer_at(b, pos + 1) == marker[1]);
        if (mode == CSS) marked &= stop - pos >= 4 &&
          buffer_at(b, stop - 2) == '*' && buffer_at(b, stop - 1) == '/';
        if (!pass) {
          uncomment &= marked;
          if (mode == CSS) for (size_t i = pos; i + 1 < stop - (marked ? 2 : 0); i++)
            if (buffer_at(b, i) == '*' && buffer_at(b, i + 1) == '/')
              return set_status(e, "selection contains a CSS comment delimiter"), 0;
        } else if (uncomment) {
          if (mode == CSS) {
            size_t close = stop - 2;
            if (close > pos + 2 && buffer_at(b, close - 1) == ' ') close--;
            if (edit_delete(e, close, stop, group, true)) return -1;
            stop = close;
          }
          size_t cut = pos + n - 1;
          if (cut < stop && buffer_at(b, cut) == ' ') cut++;
          if (edit_delete(e, pos, cut, group, true)) return -1;
        } else if (!(mode == CSS && marked)) {
          if (mode == CSS && edit_insert(e, stop, " */", 3, group, true)) return -1;
          if (edit_insert(e, pos, marker, n, group, true)) return -1;
        }
      }
    }
  }
  end = buffer_len(b) - tail;
  p->mark = forward ? first : end;
  p->cursor = forward ? end : first;
  p->preferred_col = SIZE_MAX;
  (void)key;
  return 0;
}

static int cmd_insert(edit_state * e, int key) {
  if (active_buffer(e)->kind == BUFFER_LIST) return buffer_list_key(e, key);
  if (active_buffer(e)->kind == BUFFER_FIND) {
    if (key != KEY_ENTER) return set_status(e, "read only"), 0;
    buffer * b = active_buffer(e);
    pane * p = active_pane(e);
    size_t start = line_start(b, p->cursor);
    size_t end = next_line(b, start);
    if (end > start && buffer_at(b, end - 1) == '\n') end--;
    int column = 0;
    if (b->find_group_columns) {
      size_t col = visual_col(e, b, start, p->cursor);
      size_t dir_cols = (size_t) b->find_dir_width * b->find_group_columns;
      column = col < dir_cols ? (int) (col / b->find_dir_width) :
        b->find_group_columns + (int) ((col - dir_cols) / b->find_file_width);
      if (column >= 2 * b->find_group_columns) column = 2 * b->find_group_columns - 1;
    }
    for (int field = 0; field <= column; field++) {
      while (start < end && buffer_at(b, start) != '\t') start++;
      if (start < end) start++;
    }
    size_t stop = start;
    while (stop < end && buffer_at(b, stop) != '\t') stop++;
    char path[PATH_SIZE];
    size_t n = stop - start;
    if (n >= sizeof(path)) return set_status(e, "path too long"), 0;
    for (size_t i = 0; i < n; i++) path[i] = buffer_at(b, start + i);
    path[n] = '\0';
    if (path[0] == '\0') return set_status(e, "no file"), 0;
    if (directory_path(path)) {
      if (strlen(path) + 1 < sizeof(path) && path[strlen(path) - 1] != '/') strcat(path, "/");
      find_set(e, path);
      e->find_prompt = true;
      e->find_pane = e->active_pane;
      return find_complete(e, false);
    }
    e->find_prompt = false;
    find_close_created_pane(e);
    return switch_to_path(e, path);
  }
  if (read_only_buffer(active_buffer(e))) return set_status(e, "read only"), 0;
  if (key == KEY_ENTER) return cmd_indent(e, key);
  char c = (char)key;
  pane * p = active_pane(e);
  buffer * b = active_buffer(e);
  if (edit_insert(e, p->cursor, &c, 1, ++b->history_group, true) == 0) {
    p->cursor++;
    clear_mark(e);
  }
  p->preferred_col = SIZE_MAX;
  return 0;
}

static int cmd_open_line(edit_state * e, int key) {
  if (active_buffer(e)->kind == BUFFER_LIST) return set_status(e, "read only"), 0;
  if (read_only_buffer(active_buffer(e))) return set_status(e, "read only"), 0;
  pane * p = active_pane(e);
  buffer * b = active_buffer(e);
  char c = '\n';
  if (edit_insert(e, p->cursor, &c, 1, ++b->history_group, true) == 0)
    clear_mark(e);
  p->preferred_col = SIZE_MAX;
  (void) key;
  return 0;
}

static int insert_text(edit_state * e, const char * text, size_t len) {
  if (active_buffer(e)->kind == BUFFER_LIST) return set_status(e, "read only"), 0;
  if (read_only_buffer(active_buffer(e))) return set_status(e, "read only"), 0;
  pane * p = active_pane(e);
  buffer * b = active_buffer(e);
  if (edit_insert(e, p->cursor, text, len, ++b->history_group, true) == 0) {
    p->cursor += len;
    clear_mark(e);
    action_other(e);
  }
  p->preferred_col = SIZE_MAX;
  return 0;
}

static void paste_add(output * o, char c) {
  char out = (c == '\r') ? '\n' : c;
  out_add(o, &out, 1);
}

static output read_paste(edit_state * e) {
  static const char end[] = "\x1b[201~";
  output o = {0};
  int match = 0;
  char c;
  while (input_wait(e, 20000, false) && input_read(e, &c)) {
    if (c == end[match]) {
      if (++match == (int) sizeof(end) - 1) return o;
      continue;
    }
    for (int i = 0; i < match; i++) paste_add(&o, end[i]);
    match = 0;
    if (c == end[0]) match = 1;
    else paste_add(&o, c);
  }
  for (int i = 0; i < match; i++) paste_add(&o, end[i]);
  return o;
}

static int cmd_paste(edit_state * e) {
  output o = read_paste(e);
  int rc = insert_text(e, o.data, o.len);
  free(o.data);
  return rc;
}

static bool prompt_utf8_cont(const char * text, size_t pos) {
  return ((unsigned char) text[pos] & 0xc0) == 0x80;
}

static size_t prompt_next_char(prompt_slot * s, size_t pos) {
  if (pos >= *s->len) return *s->len;
  do pos++;
  while (pos < *s->len && prompt_utf8_cont(s->text, pos));
  return pos;
}

static size_t prompt_prev_char(prompt_slot * s, size_t pos) {
  if (pos == 0) return 0;
  if (pos > *s->len) pos = *s->len;
  do pos--;
  while (pos > 0 && prompt_utf8_cont(s->text, pos));
  return pos;
}

static bool prompt_word_byte(prompt_slot * s, size_t pos) {
  if (pos >= *s->len) return false;
  unsigned char c = (unsigned char) s->text[pos];
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
    (c >= '0' && c <= '9');
}

static bool prompt_camel_boundary(prompt_slot * s, size_t pos) {
  if (pos == 0 || pos >= *s->len) return false;
  unsigned char a = (unsigned char) s->text[pos - 1];
  unsigned char c = (unsigned char) s->text[pos];
  return prompt_word_byte(s, pos - 1) && prompt_word_byte(s, pos) &&
    islower(a) && isupper(c);
}

static size_t prompt_word_forward(prompt_slot * s, size_t pos) {
  while (pos < *s->len && ! prompt_word_byte(s, pos)) pos++;
  if (pos < *s->len) pos++;
  while (pos < *s->len && prompt_word_byte(s, pos) && ! prompt_camel_boundary(s, pos)) pos++;
  return pos;
}

static size_t prompt_word_back(prompt_slot * s, size_t pos) {
  size_t original = pos;
  while (pos > 0 && ! prompt_word_byte(s, pos - 1)) pos--;
  while (pos > 0 && prompt_word_byte(s, pos - 1)) {
    if (pos != original && prompt_camel_boundary(s, pos)) break;
    pos--;
  }
  return pos;
}

static void prompt_prepare(edit_state * e, prompt_slot * s) {
  if (e->prompt_mark_text != s->text) clear_prompt_mark(e);
}

static bool prompt_region_range(edit_state * e, prompt_slot * s,
                                size_t * start, size_t * end) {
  if (! e->prompt_mark_active || e->prompt_mark_text != s->text ||
      e->prompt_mark == *s->pos) return false;
  *start = e->prompt_mark < *s->pos ? e->prompt_mark : *s->pos;
  *end = e->prompt_mark < *s->pos ? *s->pos : e->prompt_mark;
  if (*end > *s->len) *end = *s->len;
  return *start < *end;
}

static void prompt_delete(edit_state * e, prompt_slot * s,
                          size_t start, size_t end, bool kill) {
  if (start > *s->len) start = *s->len;
  if (end > *s->len) end = *s->len;
  if (start >= end) return;
  if (kill) kill_push_text(e, s->text + start, end - start);
  memmove(s->text + start, s->text + end, *s->len - end + 1);
  *s->len -= end - start;
  *s->pos = start;
  e->prompt_overflow = NULL;
  clear_prompt_mark(e);
}

static bool prompt_insert(edit_state * e, prompt_slot * s, const char * data, size_t n) {
  if (*s->pos > *s->len) *s->pos = *s->len;
  size_t start = 0, end = 0, bytes = 0;
  bool region = prompt_region_range(e, s, &start, &end);
  for (size_t i = 0; i < n; i++) if (data[i] != '\0') bytes++;
  if (bytes >= s->cap - (*s->len - (end - start))) {
    e->prompt_overflow = s->text;
    return set_footer(e, "input too long; edit or cancel"), false;
  }
  if (region) prompt_delete(e, s, start, end, false);
  memmove(s->text + *s->pos + bytes, s->text + *s->pos, *s->len - *s->pos + 1);
  for (size_t i = 0; i < n; i++) if (data[i] != '\0') s->text[(*s->pos)++] = data[i];
  *s->len += bytes;
  if (bytes) e->prompt_overflow = NULL;
  return true;
}

static bool prompt_yank(edit_state * e, prompt_slot * s) {
  output o = {0};
  bool ok = clipboard_read(&o);
  if (ok) ok = prompt_insert(e, s, o.data, o.len);
  else if (e->n_kills > 0) {
    output * k = &e->kill_ring[e->kill_head];
    ok = prompt_insert(e, s, k->data, k->len) && k->len > 0;
  }
  free(o.data);
  return ok;
}

static bool prompt_paste(prompt_slot * s, edit_state * e) {
  output o = read_paste(e);
  bool ok = prompt_insert(e, s, o.data, o.len) && o.len > 0;
  free(o.data);
  return ok;
}

static bool prompt_edit(edit_state * e, prompt_slot * s, int key) {
  size_t start;
  size_t end;
  e->footer[0] = '\0';
  if (*s->pos > *s->len) *s->pos = *s->len;
  prompt_prepare(e, s);
  if (key == KEY_LEFT || key == KEY_CTRL('b')) *s->pos = prompt_prev_char(s, *s->pos);
  else if (key == KEY_RIGHT || key == KEY_CTRL('f')) *s->pos = prompt_next_char(s, *s->pos);
  else if (key == KEY_CTRL('a')) *s->pos = 0;
  else if (key == KEY_CTRL('e')) *s->pos = *s->len;
  else if (key == KEY_META('b')) *s->pos = prompt_word_back(s, *s->pos);
  else if (key == KEY_META('f')) *s->pos = prompt_word_forward(s, *s->pos);
  else if (key == KEY_CTRL(' ')) {
    e->prompt_mark_text = s->text;
    e->prompt_mark = *s->pos;
    e->prompt_mark_active = true;
  } else if (key == KEY_CTRL('w')) {
    if (prompt_region_range(e, s, &start, &end)) prompt_delete(e, s, start, end, true);
  } else if (key == KEY_META('w')) {
    if (prompt_region_range(e, s, &start, &end)) {
      kill_push_text(e, s->text + start, end - start);
      clear_prompt_mark(e);
    }
  } else if (key == KEY_BACKSPACE) {
    if (prompt_region_range(e, s, &start, &end)) prompt_delete(e, s, start, end, false);
    else prompt_delete(e, s, prompt_prev_char(s, *s->pos), *s->pos, false);
  } else if (key == KEY_CTRL('d')) {
    if (prompt_region_range(e, s, &start, &end)) prompt_delete(e, s, start, end, false);
    else prompt_delete(e, s, *s->pos, prompt_next_char(s, *s->pos), false);
  } else if (key == KEY_META(KEY_BACKSPACE))
    prompt_delete(e, s, prompt_word_back(s, *s->pos), *s->pos, false);
  else if (key == KEY_META('d'))
    prompt_delete(e, s, *s->pos, prompt_word_forward(s, *s->pos), false);
  else if (key == KEY_CTRL('k')) prompt_delete(e, s, *s->pos, *s->len, true);
  else if (key == KEY_CTRL('y')) {
    if (! prompt_yank(e, s)) return false;
    clear_prompt_mark(e);
  } else if (key == KEY_PASTE_START) {
    if (! prompt_paste(s, e)) return false;
    clear_prompt_mark(e);
  } else if (key >= 32 && key < 256) {
    if (! prompt_insert(e, s, &(char){(char) key}, 1)) return false;
    clear_prompt_mark(e);
  }
  else return false;
  return true;
}

static bool fallback_text_byte(char c) {
  unsigned char uc = (unsigned char) c;
  return uc >= 32 && uc != 127;
}

static bool fallback_context(edit_state * e, int key) {
  return key >= 32 && key < 127 && e->prefix == 0 && ! e->find_prompt && e->switch_default < 0 &&
    (!e->spell.choosing || e->spell.native) &&
    ! e->command_prompt && ! e->comment_prompt && ! e->run_prompt && ! e->input_prompt &&
    ! e->search_prompt && ! e->replace_phase &&
    ! e->debug_recording && ! e->debug_note_prompt &&
    active_buffer(e)->kind != BUFFER_LIST && ! read_only_buffer(active_buffer(e));
}

static int fast_insert(edit_state * e, int key) {
  output o = {0};
  char c = (char) key;
  paste_add(&o, c);
  while (o.len < PASTE_FALLBACK_MAX && input_wait(e, 0, false) && input_read(e, &c)) {
    if (! fallback_text_byte(c)) {
      input_unread(e, c);
      break;
    }
    paste_add(&o, c);
  }
  int rc = insert_text(e, o.data, o.len);
  free(o.data);
  return rc;
}

static bool arrow_key(int key) {
  return key == KEY_UP || key == KEY_DOWN || key == KEY_LEFT || key == KEY_RIGHT;
}

static long long monotonic_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void input_unread_event(edit_state * e, key_event * ev) {
  for (int i = ev->n_raw - 1; i >= 0; i--) input_unread(e, (char) ev->raw[i]);
}

// Collect wheel reports within one frame of work. Keep keyboard repeats lossless.
static bool dispatch_arrows(edit_state * e, key_event ev, long long deadline) {
  int key = ev.key;
  for (int i = 0;; i++) {
    pane * p = active_pane(e);
    size_t pos = p->cursor, top = p->top;
    dispatch(e, key);
    if (ev.wheel && pos == p->cursor && top == p->top) return true;
    if (i + 1 >= ARROW_BATCH_MAX || monotonic_ms() >= deadline || !input_wait(e, 0, false)) break;
    key_event next = read_key_event(e, 0);
    if (next.key != key || next.wheel != ev.wheel) {
      input_unread_event(e, &next);
      break;
    }
  }
  return false;
}

static bool path_suffix(const char * path, const char * suffix) {
  size_t n = strlen(path);
  size_t m = strlen(suffix);
  return n >= m && strcmp(path + n - m, suffix) == 0;
}

static int cmd_quote(edit_state * e, int key) {
  e->prefix = key;
  set_status(e, "C-q");
  return 0;
}

static int cmd_literal(edit_state * e, int key) {
  if (read_only_buffer(active_buffer(e))) return set_status(e, "read only"), 0;
  char c = (key == KEY_ENTER) ? '\n' :
    (key == KEY_CTRL('i')) ? '\t' : (char) key;
  pane * p = active_pane(e);
  buffer * b = active_buffer(e);
  if (edit_insert(e, p->cursor, &c, 1, ++b->history_group, true) == 0) {
    p->cursor++;
    clear_mark(e);
  }
  p->preferred_col = SIZE_MAX;
  return 0;
}

static int cmd_undo(edit_state * e, int key) {
  if (read_only_buffer(active_buffer(e))) return set_status(e, "read only"), 0;
  buffer * b = active_buffer(e);
  if (b->undo_at <= (b->suggested ? b->suggested_history_start : 0)) {
    set_status(e, "no undo");
    (void) key;
    return 0;
  }

  int end = b->undo_at;
  unsigned group = b->history[end - 1].group;
  int start = end - 1;
  while (start > 0 && b->history[start - 1].group == group) start--;

  unsigned undo_group = ++b->history_group;
  pane * p = active_pane(e);
  for (int i = end - 1; i >= start; i--) {
    // Recording the inverse can reallocate the history array.
    history h = b->history[i];
    if (h.kind == HIST_INSERT) {
      edit_delete(e, h.pos, h.pos + h.len, undo_group, false);
      p->cursor = h.pos;
    } else {
      edit_insert(e, h.pos, h.text, h.len, undo_group, false);
      p->cursor = h.pos + h.len;
    }
  }
  p->preferred_col = SIZE_MAX;
  if (b->redo_end < end) b->redo_end = end;
  b->undo_at = start;
  buffer_refresh_dirty(b);
  track_rebuild(b);
  set_status(e, "undo");
  (void) key;
  return 0;
}

static int cmd_redo(edit_state * e, int key) {
  if (read_only_buffer(active_buffer(e))) return set_status(e, "read only"), 0;
  buffer * b = active_buffer(e);
  if (b->redo_end <= b->undo_at) {
    set_status(e, "no redo");
    (void) key;
    return 0;
  }

  int start = b->undo_at;
  unsigned group = b->history[start].group;
  int end = start + 1;
  while (end < b->redo_end && b->history[end].group == group) end++;

  pane * p = active_pane(e);
  for (int i = start; i < end; i++) {
    history * h = &b->history[i];
    if (h->kind == HIST_INSERT) {
      edit_insert_raw(e, h->pos, h->text, h->len);
      p->cursor = h->pos + h->len;
    } else {
      edit_delete_raw(e, h->pos, h->pos + h->len);
      p->cursor = h->pos;
    }
  }
  p->preferred_col = SIZE_MAX;
  b->undo_at = end;
  buffer_refresh_dirty(b);
  track_rebuild(b);
  set_status(e, "redo");
  (void) key;
  return 0;
}

static bool markdown_heading(buffer * b, size_t start, size_t end) {
  const char * path = b->path ? b->path : "";
  if (! (path_suffix(path, ".md") || path_suffix(path, ".markdown")))
    return false;
  size_t i = start;
  while (i < end && i - start < 4 && buffer_at(b, i) == ' ') i++;
  if (i >= end || buffer_at(b, i) != '#') return false;
  while (i < end && buffer_at(b, i) == '#') i++;
  return i < end && (buffer_at(b, i) == ' ' || buffer_at(b, i) == '\t');
}

typedef struct {
  size_t start, text, end;
  enum { FILL_BREAK, FILL_PLAIN, FILL_COMMENT } kind;
} fill_line;

static fill_line fill_line_at(buffer * b, size_t start) {
  size_t end = line_end(b, start), text = start;
  fill_line stop = {start, end, end, FILL_BREAK};
  while (text < end && isspace((unsigned char) buffer_at(b, text))) text++;
  if (text == end || markdown_heading(b, start, end)) return stop;
  syntax_point syntax = syntax_before(b, start);
  if (syntax.quote) return stop;

  const char * path = b->path ? b->path : "";
  enum code_mode mode = code_mode(b);
  bool hash = mode == PYTHON || mode == SHELL, bang = mode == FORTRAN;
  bool slash = !hash && !bang && !path_suffix(path, ".md") &&
    !path_suffix(path, ".markdown") && !path_suffix(path, ".txt");
  char c = buffer_at(b, text), next = text + 1 < end ? buffer_at(b, text + 1) : '\0';
  size_t marker = text;
  if (syntax.block) {
    // Leave delimiters on their original lines, including nested Swift comments.
    for (size_t i = text; i + 1 < end; i++) {
      char a = buffer_at(b, i), z = buffer_at(b, i + 1);
      if ((a == '*' && z == '/') || (a == '/' && z == '*')) return stop;
    }
    if (c == '*' && (next == '\0' || isspace((unsigned char) next))) marker++;
  } else if (slash && c == '/' && next == '/') {
    marker += 2;
    if (marker < end && buffer_at(b, marker) == '!') marker++;
    else while (marker < end && buffer_at(b, marker) == '/') marker++;
  } else if (slash && c == '/' && next == '*') return stop;
  else if ((hash && c == '#') || (bang && c == '!')) {
    if (hash && start == 0 && next == '!') return stop;
    do { marker++; } while (marker < end && buffer_at(b, marker) == c);
  } else return (fill_line){start, text, end, FILL_PLAIN};

  // A marker on its own separates paragraphs. Extra padding after it is preformatted.
  if (marker > text && marker < end && isspace((unsigned char) buffer_at(b, marker))) marker++;
  if (marker == end || isspace((unsigned char) buffer_at(b, marker))) return stop;
  return (fill_line){start, marker, end, FILL_COMMENT};
}

static bool same_fill(buffer * b, fill_line a, fill_line z) {
  if (a.kind != z.kind) return false;
  if (a.kind == FILL_PLAIN) return true;
  size_t n = a.text - a.start;
  if (n != z.text - z.start) return false;
  for (size_t i = 0; i < n; i++)
    if (buffer_at(b, a.start + i) != buffer_at(b, z.start + i)) return false;
  return true;
}

static int cmd_fill_paragraph(edit_state * e, int key) {
  if (read_only_buffer(active_buffer(e))) return set_status(e, "read only"), 0;
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  fill_line first = fill_line_at(b, line_start(b, p->cursor)), last = first;
  if (first.kind == FILL_BREAK) return set_status(e, "empty or formatted paragraph"), 0;
  while (first.start > 0) {
    fill_line prev = fill_line_at(b, prev_line(b, first.start));
    if (!same_fill(b, first, prev)) break;
    first = prev;
  }
  size_t len = buffer_len(b);
  while (last.end < len) {
    fill_line next = fill_line_at(b, next_line(b, last.end));
    if (!same_fill(b, last, next)) break;
    last = next;
  }
  size_t start = first.start, end = last.end, prefix = first.text - start;
  size_t width = visual_col(e, b, start, first.text), col = width;
  output out = {0};
  bool any = false;

  for (size_t i = first.text; i < end;) {
    char c = buffer_at(b, i);
    if (isspace((unsigned char) c)) {
      i += 1 + ((c == '\n' && first.kind == FILL_COMMENT) ? prefix : 0);
      continue;
    }
    size_t word = i, cols = 0, expected = out.len + any;
    do {
      i += utf8_len_at(b, i, end);
      cols++;
    } while (i < end && !isspace((unsigned char) buffer_at(b, i)));
    bool wrap = any && col + 1 + cols > FILL_COLUMN;
    if (any) out_s(&out, wrap ? "\n" : " ");
    if (!any || wrap) {
      for (size_t j = start; j < first.text; j++)
        out_add(&out, &(char){buffer_at(b, j)}, 1);
      col = width;
      expected += prefix;
    } else col++;
    for (size_t j = word; j < i; j++) out_add(&out, &(char){buffer_at(b, j)}, 1);
    if (out.len != expected + i - word) {
      free(out.data);
      return set_status(e, "cannot fill paragraph"), 0;
    }
    col += cols;
    any = true;
  }

  bool changed = out.len != end - start;
  for (size_t i = 0; !changed && i < out.len; i++) changed = out.data[i] != buffer_at(b, start + i);
  unsigned group = changed ? ++b->history_group : b->history_group;
  if (!changed || (edit_delete(e, start, end, group, true) == 0 &&
      edit_insert(e, start, out.data, out.len, group, true) == 0)) {
    p->cursor = start + out.len;
    p->preferred_col = SIZE_MAX;
    set_status(e, "fill paragraph");
  }
  free(out.data);
  (void) key;
  return 0;
}

static int cmd_toggle_read_only(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  if (b->kind == BUFFER_LIST || b->kind == BUFFER_HELP)
    return set_status(e, "read only"), 0;
  b->read_only = ! b->read_only;
  set_status(e, "read only %s", b->read_only ? "on" : "off");
  (void) key;
  return 0;
}

static int cmd_toggle_wrap(edit_state * e, int key) {
  pane * p = active_pane(e);
  p->wrap = (p->wrap + 1) % 3;
  p->top = line_start(active_buffer(e), p->top);
  p->recenter = 0;
  p->preferred_col = SIZE_MAX;
  if (p->wrap) p->left_col = 0;
  set_status(e, "wrap %s", p->wrap == 2 ? "words" : p->wrap ? "characters" : "off");
  (void) key;
  return 0;
}

static int buffer_replace_text(buffer * b, const char * text, size_t len) {
  char * data = malloc(len + GAP_SIZE);
  if (data == NULL) return -1;
  memcpy(data + GAP_SIZE, text, len);
  free(b->data);
  b->data = data;
  b->cap = len + GAP_SIZE;
  b->gap_a = 0;
  b->gap_b = GAP_SIZE;
  buffer_set_scores(b, NULL, 0);
  history_free_buffer(b);
  b->dirty = false;
  return 0;
}

static void review_clear(buffer * b) {
  for (int i = 0; i < b->n_comments; i++) free(b->comments[i].text);
  memset(b->comments, 0, sizeof(b->comments));
  b->n_comments = 0;
  free(b->base);
  b->base = NULL;
  b->base_len = 0;
  track_clear(b);
  b->suggested = false;
  b->comments_visible = false;
}

static int cmd_suggested(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  (void) key;
  if (b->chat || b->kind != BUFFER_FILE) return set_status(e, "suggestions need a file"), 0;
  if (b->suggested) return set_status(e, "suggested changes already on"), 0;
  if (b->dirty) return set_status(e, "save before starting suggestions"), 0;
  b->base = buffer_text(b, &b->base_len);
  if (b->base == NULL) return set_status(e, "cannot start suggestions"), 0;
  b->suggested = true;
  e->review_expand_pending = true;
  b->suggested_history_start = b->undo_at;
  b->comments_visible = true;
  track_rebuild(b);
  set_status(e, "suggested changes on");
  return 0;
}

static bool begin_comment(edit_state * e, int source, int index, size_t pos) {
  buffer * b = &e->buffers[source];
  if (index >= 0) {
    if (index >= b->n_comments) return false;
    edit_comment * c = &b->comments[index];
    size_t len = strlen(c->text);
    if (len >= sizeof(e->comment)) return set_status(e, "comment too long to edit"), false;
    memcpy(e->comment, c->text, len + 1);
    e->comment_len = len;
    e->comment_pos = pos < len ? pos : len;
    if (active_buffer(e)->kind == BUFFER_REVIEW)
      for (int i = 0; i < e->n_panes; i++) if (e->panes[i].buffer == source) {
        e->active_pane = i;
        e->panes[i].cursor = c->start;
        break;
      }
  } else {
    e->comment[0] = '\0';
    e->comment_len = e->comment_pos = 0;
  }
  e->comment_source = source;
  e->comment_started_review = false;
  e->comment_edit = index;
  e->comment_prompt = true;
  e->prompt_overflow = NULL;
  clear_prompt_mark(e);
  set_status(e, index >= 0 ? "editing comment" : "comment: ");
  return true;
}

static int cmd_comment(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  (void) key;
  if (b->kind == BUFFER_REVIEW) {
    size_t text_pos;
    int index = review_comment_at(b, p->cursor, &text_pos);
    if (index >= 0 && b->review_source >= 0 && b->review_source < e->n_buffers)
      begin_comment(e, b->review_source, index, text_pos);
    else set_status(e, "place cursor on comment text");
    return 0;
  }
  bool starting = !b->suggested;
  if (starting) cmd_suggested(e, 0);
  if (! b->suggested) return 0;
  int source = (int) (b - e->buffers);
  size_t start, end;
  bool selection = region_range(p, &start, &end);
  int index = nearest_comment(b, p->cursor);
  if (index >= 0 && p->cursor >= b->comments[index].start &&
      (p->cursor < b->comments[index].end ||
       (b->comments[index].start == b->comments[index].end &&
        p->cursor == b->comments[index].start)))
    return begin_comment(e, source, index, strlen(b->comments[index].text)), 0;
  if (b->n_comments >= COMMENT_MAX) return set_status(e, "too many comments"), 0;
  e->comment_start = selection ? start : line_start(b, p->cursor);
  e->comment_end = selection ? end : line_end(b, p->cursor);
  begin_comment(e, source, -1, 0);
  e->comment_started_review = starting;
  return 0;
}

static int comment_submit(edit_state * e) {
  buffer * b = &e->buffers[e->comment_source];
  e->comment_prompt = false;
  if (e->comment_len == 0) return set_status(e, "empty comment"), 0;
  if (e->comment_edit >= 0 && !strcmp(b->comments[e->comment_edit].text, e->comment))
    return set_status(e, "comment unchanged"), 0;
  char * text = _dup(e->comment);
  if (!text) return set_status(e, "comment failed"), 0;
  if (e->comment_edit >= 0) {
    free(b->comments[e->comment_edit].text);
    b->comments[e->comment_edit].text = text;
  } else {
    edit_comment * c = &b->comments[b->n_comments++];
    c->start = e->comment_start;
    c->end = e->comment_end;
    c->text = text;
  }
  b->dirty = true;
  b->comments_visible = true;
  clear_mark(e);
  b->review_version++;
  set_status(e, e->comment_edit >= 0 ? "comment edited" : "comment added");
  return 0;
}

static int comment_dispatch(edit_state * e, int key) {
  if (key == KEY_ENTER) return clear_prompt_mark(e), comment_submit(e);
  // Move one visible row so long comments can scroll through the footer.
  if (key == KEY_UP || key == KEY_DOWN) {
    size_t column = strlen("comment: ");
    for (size_t i = 0; i < e->comment_pos; i++)
      if (((unsigned char) e->comment[i] & 0xc0) != 0x80) column++;
    column = key == KEY_UP ? (column > (size_t)e->cols ? column - (size_t)e->cols : 0) :
      column + (size_t)e->cols;
    size_t pos = 0, target = column > strlen("comment: ") ? column - strlen("comment: ") : 0;
    while (pos < e->comment_len && target > 0) {
      pos++;
      while (pos < e->comment_len && ((unsigned char)e->comment[pos] & 0xc0) == 0x80) pos++;
      target--;
    }
    e->comment_pos = pos;
    clear_prompt_mark(e);
    return 0;
  }
  prompt_slot s = {"comment: ", e->comment, &e->comment_len,
                   &e->comment_pos, sizeof(e->comment)};
  prompt_edit(e, &s, key);
  set_status(e, "comment: %s", e->comment);
  return 0;
}

static int cmd_delete_comment(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  int i = nearest_comment(b, active_pane(e)->cursor);
  (void) key;
  if (i < 0) return set_status(e, "no comment"), 0;
  free(b->comments[i].text);
  memmove(&b->comments[i], &b->comments[i + 1],
          (size_t) (b->n_comments - i - 1) * sizeof(edit_comment));
  b->n_comments--;
  b->review_version++;
  b->dirty = true;
  set_status(e, "comment deleted");
  return 0;
}

static int cmd_comments(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  if (b->kind == BUFFER_REVIEW && b->review_source >= 0)
    b = &e->buffers[b->review_source];
  (void) key;
  if (! b->suggested) return set_status(e, "no suggested changes"), 0;
  b->comments_visible = ! b->comments_visible;
  set_status(e, "comments %s", b->comments_visible ? "shown" : "hidden");
  return 0;
}

static int cmd_accept_all(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  char path[PATH_SIZE + 8];
  (void) key;
  if (! b->suggested) return set_status(e, "no suggested changes"), 0;
  b->suggested = false;
  if (buffer_save_source(b) != 0) {
    b->suggested = true;
    return set_status(e, "accept failed"), 0;
  }
  edits_path(b, path, sizeof(path));
  unlink(path);
  review_clear(b);
  set_status(e, "accepted all changes");
  return 0;
}

static int cmd_reject_all(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  char path[PATH_SIZE + 8];
  (void) key;
  if (! b->suggested) return set_status(e, "no suggested changes"), 0;
  char * base = b->base;
  size_t base_len = b->base_len;
  if (buffer_replace_text(b, base, base_len) != 0) return set_status(e, "reject failed"), 0;
  free(base);
  edits_path(b, path, sizeof(path));
  unlink(path);
  b->base = NULL;
  review_clear(b);
  clamp_panes(e, active_pane(e)->buffer);
  set_status(e, "rejected all changes");
  return 0;
}

static int cmd_save(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  if (b->kind == BUFFER_SCRATCH) set_status(e, "scratch not saved");
  else if (read_only_buffer(b)) set_status(e, "read only");
  else set_status(e, (buffer_save(b) == 0) ? "saved" : "save failed");
  (void) key;
  return 0;
}

static int active_file_path(edit_state * e, char * path, size_t n) {
  buffer * b = active_buffer(e);
  if (b->kind != BUFFER_FILE) return -1;
  return path_absolute(b->path, path, n);
}

static int run_complete(edit_state * e, prompt_slot * s) {
  // Decode the shell word up to the cursor without evaluating the command.
  char word[COMMAND_SIZE], quote = 0;
  size_t len = 0, start = 0, pos = *s->pos;
  for (size_t i = 0; i < pos; i++) {
    char c = s->text[i];
    if (!quote && (isspace((unsigned char)c) || strchr(";|&()<>", c))) {
      len = 0;
      start = i + 1;
    } else if (!quote && (c == '\'' || c == '"')) quote = c;
    else if (quote && c == quote) quote = 0;
    else if (c == '\\' && quote != '\'' && i + 1 < pos &&
             (!quote || strchr("\"\\$`", s->text[i + 1]))) word[len++] = s->text[++i];
    else word[len++] = c;
  }
  word[len] = '\0';

  // Resolve the directory while keeping the user's spelling in the prompt.
  const char * prefix = word, * base = file_name(word);
  char root[PATH_SIZE] = "", dir[PATH_SIZE];
  if (pos - start >= 2 && !strncmp(s->text + start, "~/", 2)) {
    if (path_absolute("~", root, sizeof(root))) return set_footer(e, "no home directory"), 0;
    prefix++;
  } else if (word[0] != '/') {
    if (active_file_path(e, root, sizeof(root))) return set_footer(e, "no file"), 0;
    root[file_name(root) - root] = '\0';
  }
  if (snprintf(dir, sizeof(dir), "%s%.*s", root, (int)(base - prefix), prefix) >= (int)sizeof(dir))
    return set_footer(e, "path too long"), 0;
  DIR * d = opendir(dir);
  if (!d) return set_footer(e, "no such directory"), 0;
  char match[PATH_SIZE] = "", choices[STATUS_SIZE] = "";
  int count = 0;
  for (struct dirent * ent; (ent = readdir(d));) {
    const char * name = ent->d_name;
    if ((*name == '.' && *base != '.') || !strcmp(name, ".") || !strcmp(name, "..") ||
        !starts_with(name, base)) continue;
    const char * p = name;
    while (*p && !iscntrl((unsigned char)*p)) p++;
    if (*p) continue;
    if (count) common_prefix(match, name);
    else snprintf(match, sizeof(match), "%s", name);
    size_t used = strlen(choices);
    snprintf(choices + used, sizeof(choices) - used, "%s%s", count ? "  " : "", name);
    count++;
  }
  struct stat st;
  bool directory = count == 1 && !fstatat(dirfd(d), match, &st, 0) && S_ISDIR(st.st_mode);
  closedir(d);
  if (!count) return set_footer(e, "no match"), 0;

  // Escape only the new suffix, respecting any open quote.
  char suffix[4 * sizeof(match) + 4];
  size_t n = 0;
  for (const char * p = match + strlen(base); *p; p++) {
    if ((quote == '\'' && *p == '\'') || (quote == '"' && *p == '!')) {
      suffix[n++] = quote;
      suffix[n++] = '\\';
      suffix[n++] = *p;
      suffix[n++] = quote;
      continue;
    }
    if ((!quote && (unsigned char)*p < 128 && !isalnum((unsigned char)*p) && !strchr("._-+/", *p)) ||
        (quote == '"' && strchr("\"\\$`", *p))) suffix[n++] = '\\';
    suffix[n++] = *p;
  }
  if (directory && s->text[pos] != '/') suffix[n++] = '/';
  else if (count == 1 && pos == *s->len) {
    if (quote) suffix[n++] = quote;
    suffix[n++] = ' ';
  }
  if (!n && count > 1) return set_footer(e, "%d matches: %s", count, choices), 0;
  // Reuse a matching tail when completing in the middle of a path.
  size_t overlap = *s->len - pos;
  if (overlap > n) overlap = n;
  while (overlap && memcmp(suffix + n - overlap, s->text + pos, overlap)) overlap--;
  clear_prompt_mark(e);
  if (prompt_insert(e, s, suffix, n - overlap)) *s->pos += overlap;
  return 0;
}

static int run_start(edit_state * e, const char * dir) {
  // Give the command a foreground terminal so programs line-buffer their output.
  pane_rect pane = pane_area(e, e->active_pane);
  struct winsize ws = {.ws_row = pane.rows, .ws_col = pane.cols};
  int master;
  pid_t pid = forkpty(&master, NULL, NULL, &ws);
  if (pid < 0) return -1;
  if (pid == 0) {
    struct termios tty;
    if (tcgetattr(STDOUT_FILENO, &tty) == 0) {
      tty.c_oflag &= (tcflag_t)~OPOST;
      tcsetattr(STDOUT_FILENO, TCSANOW, &tty);
    }
    // The output pane is read-only. Commands reading stdin still receive EOF.
    int nullfd = open("/dev/null", O_RDONLY);
    if (nullfd < 0 || dup2(nullfd, STDIN_FILENO) < 0) _exit(1);
    close(nullfd);
    setenv("TERM", "dumb", 1);
    if (chdir(dir) != 0) { perror(dir); _exit(1); }
    const char * shell = getenv("SHELL");
    if (shell == NULL || shell[0] == '\0') shell = "/bin/sh";
    char script[COMMAND_SIZE + 16];
    snprintf(script, sizeof(script), "set +m\n%s", e->run_cmd);
    execl(shell, file_name(shell), "-ic", script, (char *) NULL);
    _exit(127);
  }
  e->run_pid = pid;
  e->run_fd = master;
  if (e->raw && fcntl(master, F_SETFL, O_NONBLOCK) < 0) {
    run_poll(e, true);
    return -1;
  }
  e->run_remaining = env_run_output_max();
  e->run_truncated = false;
  return 0;
}

// Follow the end in each output pane until its reader moves away.
static void run_append(edit_state * e, const char * text, size_t n) {
  int id = run_buffer(e);
  if (id < 0) return;
  buffer * b = &e->buffers[id];
  size_t end = buffer_len(b);
  if (buffer_insert(b, end, text, n)) return;
  b->dirty = false;
  for (int i = 0; i < e->n_panes; i++)
    if (e->panes[i].buffer == id && e->panes[i].cursor == end)
      e->panes[i].cursor += n;
}

// Read one chunk per frame so the editor stays usable while a command runs.
static void run_poll(edit_state * e, bool cancel) {
  if (!e->run_pid) return;
  if (cancel && kill(-e->run_pid, SIGKILL) < 0) kill(e->run_pid, SIGKILL);
  if (e->run_fd >= 0) {
    char buf[65536];
    ssize_t n = cancel ? 0 : read(e->run_fd, buf, sizeof(buf));
    if (n > 0) {
      size_t keep = (size_t)n < e->run_remaining ? (size_t)n : e->run_remaining;
      if (keep) run_append(e, buf, keep);
      e->run_remaining -= keep;
      if (keep < (size_t)n && !e->run_truncated) {
        const char * msg = "\n[output truncated]\n";
        run_append(e, msg, strlen(msg));
        e->run_truncated = true;
      }
      return;
    }
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    close(e->run_fd);
    e->run_fd = -1;
  }
  int status = 0;
  pid_t done;
  do done = waitpid(e->run_pid, &status, cancel || !e->raw ? 0 : WNOHANG);
  while (done < 0 && errno == EINTR);
  if (!done) return;
  e->run_pid = 0;
  int code = cancel ? 130 : done < 0 ? -1 : WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
  char message[64];
  snprintf(message, sizeof(message), "\n%sexit %d\n", cancel ? "[run canceled]\n" : "", code);
  run_append(e, message, strlen(message));
  if (!status_busy(e)) set_status(e, "exit %d", code);
}

static int show_run_buffer(edit_state * e, const char * header) {
  int source = e->active_pane, target = source;
  if (e->n_panes == 1) {
    // Terminal columns are typically half as wide as rows are tall.
    struct winsize ws = {0};
    bool pixels = !ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) && ws.ws_xpixel && ws.ws_ypixel;
    bool tall = pixels ? ws.ws_ypixel >= ws.ws_xpixel : 2 * e->rows >= e->cols;
    split_pane(e, tall ? LAYOUT_ROWS : LAYOUT_COLS);
    if (e->n_panes == 2) target = 1;
  } else {
    int first = source + 1 < e->n_panes ? source + 1 : 0;
    int limit = first ? e->n_panes : source;
    int best = INT_MAX;
    for (int i = first; i < limit; i++) {
      pane_rect r = pane_area(e, i);
      if (r.rows * r.cols < best) best = r.rows * r.cols, target = i;
    }
  }
  int id = run_buffer(e);
  if (id < 0) {
    id = e->n_buffers;
    if (!reserve_buffer_slot(e, id)) return -1;
  }
  if (buffer_set_text(&e->buffers[id], "*run*", BUFFER_RUN, header)) return -1;
  e->buffers[id].run_header_end = strlen(header);
  if (id == e->n_buffers) e->n_buffers++;
  clamp_panes(e, id);
  e->active_pane = target;
  leave_pane_buffer(e);
  e->panes[target] = (pane){.buffer=id, .cursor=strlen(header), .preferred_col=SIZE_MAX};
  refresh_buffer_list(e);
  return 0;
}

static int run_submit(edit_state * e) {
  char path[PATH_SIZE];
  char dir[PATH_SIZE];
  e->run_prompt = false;
  e->footer[0] = 0;
  if (!e->run_len) return set_status(e, "no command"), 0;
  if (active_file_path(e, path, sizeof(path))) return set_status(e, "no file"), 0;
  if (save_modified_file(e, active_buffer(e))) return 0;
  if (run_config_save(path, e->run_cmd)) return set_status(e, "config failed"), 0;
  if (path_parent(path, dir, sizeof(dir)) != 0) return set_status(e, "path too long"), 0;
  time_t started = time(NULL);
  char stamp[64], header[PATH_SIZE + COMMAND_SIZE + 128];
  strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S %Z", localtime(&started));
  snprintf(header, sizeof(header), "started: %s\ncmd: %s\ndir: %s\n\n", stamp, e->run_cmd, dir);
  if (show_run_buffer(e, header)) return set_status(e, "cannot create output buffer"), 0;
  if (run_start(e, dir)) {
    snprintf(header, sizeof(header), "cannot start command: %s\n", strerror(errno));
    run_append(e, header, strlen(header));
    return set_status(e, "cannot start command"), 0;
  }
  set_status(e, "running (C-g in *run* cancels)");
  while (!e->raw && e->run_pid) run_poll(e, false);
  return 0;
}

static int cmd_run(edit_state * e, int key) {
  char path[PATH_SIZE];
  (void) key;
  if (e->run_pid) return set_status(e, "command running (C-g in *run* cancels)"), 0;
  if (active_file_path(e, path, sizeof(path)) != 0) return set_status(e, "no file"), 0;
  e->run_cmd[0] = '\0';
  int loaded = run_config_load(path, e->run_cmd, sizeof(e->run_cmd));
  e->run_len = strlen(e->run_cmd);
  e->run_pos = e->run_len;
  e->run_prompt = true;
  e->prompt_overflow = NULL;
  clear_prompt_mark(e);
  set_status(e, "run: %s", e->run_cmd);
  if (loaded == -2) set_footer(e, "saved command too long");
  return 0;
}

static int open_find_path(edit_state * e) {
  if (e->find_len == 0) {
    e->find_prompt = false;
    return set_status(e, "no file"), 0;
  }
  char path[PATH_SIZE];
  if (path_absolute(e->find_path, path, sizeof(path)) != 0) {
    e->find_prompt = false;
    return set_status(e, "bad path"), 0;
  }
  struct stat st;
  if (stat(path, &st) == 0) {
    if (! S_ISDIR(st.st_mode)) {
      e->find_prompt = false;
      find_close_created_pane(e);
      return switch_to_path(e, path);
    }
    e->find_prompt = false;
    return set_status(e, "open failed"), 0;
  }
  char dir[PATH_SIZE];
  char prefix[PATH_SIZE];
  char base[PATH_SIZE];
  path_parts(path, dir, prefix, base);
  if (! regex_path(base)) {
    if (find_start_mkdir_prompt(e, path)) return 0;
    e->find_prompt = false;
    find_close_created_pane(e);
    return switch_to_path(e, path);
  }

  char match[PATH_SIZE] = "";
  output footer = {0};
  output paths = {0};
  int n = 0;
  DIR * d = opendir(dir);
  if (d == NULL) {
    if (find_start_mkdir_prompt(e, path)) return 0;
    return set_status(e, "no such directory"), 0;
  }
  for (struct dirent * ent = readdir(d); ent != NULL; ent = readdir(d)) {
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
    if (! find_name_matches(ent->d_name, base, true)) continue;
    if (n++ == 0) snprintf(match, sizeof(match), "%s", ent->d_name);
    if (snprintf(path, sizeof(path), "%s%s", prefix, ent->d_name) >= (int) sizeof(path)) {
      closedir(d);
      free(footer.data);
      free(paths.data);
      return set_footer(e, "path too long"), 0;
    }
    out_f(&footer, "%s%s%s", footer.len ? " " : "", ent->d_name,
          directory_path(path) ? "/" : "");
    find_complete_line(&paths, ent->d_name, path);
  }
  closedir(d);
  if (n == 0) {
    free(footer.data);
    free(paths.data);
    if (find_start_mkdir_prompt(e, path)) return 0;
    e->find_prompt = false;
    find_close_created_pane(e);
    return switch_to_path(e, path);
  }
  if (n > 1) {
    int rc = footer.len <= footer_message_cols(e) ?
      (set_footer(e, "%s", footer.data), 0) : show_find_completions(e, &paths);
    free(footer.data);
    free(paths.data);
    return rc;
  }

  if (snprintf(path, sizeof(path), "%s%s", prefix, match) >= (int) sizeof(path)) {
    free(footer.data);
    free(paths.data);
    return set_footer(e, "path too long"), 0;
  }
  if (directory_path(path)) {
    if (strlen(path) + 1 < sizeof(path)) strcat(path, "/");
    find_set(e, path);
    free(footer.data);
    free(paths.data);
    return set_status(e, "find file: %s", e->find_path), 0;
  }
  e->find_prompt = false;
  find_close_created_pane(e);
  free(footer.data);
  free(paths.data);
  return switch_to_path(e, path);
}

static int cmd_find_file(edit_state * e, int key) {
  e->chat_save_as = false;
  char current[PATH_SIZE];
  (void) key;
  e->find_path[0] = '\0';
  if (active_buffer(e)->kind == BUFFER_FILE &&
      path_absolute(active_buffer(e)->path, current, sizeof(current)) == 0) {
    char * slash = strrchr(current, '/');
    if (slash != NULL)
      snprintf(e->find_path, sizeof(e->find_path), "%.*s",
               (int) (slash - current + 1), current);
  } else if (active_buffer(e)->kind == BUFFER_SCRATCH && e->find_home &&
             getenv("HOME") != NULL && getenv("HOME")[0] != '\0') {
    snprintf(e->find_path, sizeof(e->find_path), "~/");
  } else if (active_buffer(e)->kind == BUFFER_SCRATCH &&
             getcwd(current, sizeof(current)) != NULL) {
    size_t n = strlen(current);
    if (snprintf(e->find_path, sizeof(e->find_path), "%s%s", current,
                 n > 0 && current[n - 1] == '/' ? "" : "/") >= (int) sizeof(e->find_path))
      return set_status(e, "path too long"), 0;
  }
  e->find_len = strlen(e->find_path);
  e->find_pos = e->find_len;
  e->find_origin_pane = e->active_pane;
  e->find_prompt = true;
  e->find_mkdir_prompt = false;
  e->prompt_overflow = NULL;
  clear_prompt_mark(e);
  set_status(e, "find file: %s", e->find_path);
  return 0;
}

// Remove the buffer slot and remap references to the surviving buffers.
static void remove_buffer(edit_state *e, int dead, int next) {
  for (int i = 0; i < e->n_panes; i++) {
    if (e->panes[i].buffer == dead) {
      e->panes[i].buffer = next;
      e->panes[i].cursor = e->buffers[next].cursor;
      e->panes[i].top = e->buffers[next].top;
      e->panes[i].preferred_col = SIZE_MAX;
      e->panes[i].mark_active = false;
    }
  }
  for (int i = 0; i < e->n_buffers; i++) if (e->buffers[i].kind == BUFFER_REVIEW) {
    if (e->buffers[i].review_source == dead) e->buffers[i].review_source = -1;
    else if (e->buffers[i].review_source > dead) e->buffers[i].review_source--;
  }
  if (e->buffers[dead].kind == BUFFER_RUN) run_poll(e, true);
  buffer_free(&e->buffers[dead]);
  memmove(e->buffers + dead, e->buffers + dead + 1,
          (size_t) (e->n_buffers - dead - 1) * sizeof(buffer));
  e->n_buffers--;
  memset(&e->buffers[e->n_buffers], 0, sizeof(buffer));
  for (int i = 0; i < e->n_panes; i++) {
    if (e->panes[i].return_buffer == dead) e->panes[i].return_buffer = next;
    if (e->panes[i].return_buffer > dead) e->panes[i].return_buffer--;
    if (e->panes[i].buffer > dead) e->panes[i].buffer--;
  }
}

static bool kill_buffer(edit_state *e, int dead, bool save) {
  buffer *b = &e->buffers[dead];
  if (b->kind == BUFFER_LIST) return set_status(e, "read only"), false;
  if (b->kind == BUFFER_REVIEW && b->review_source >= 0)
    e->buffers[b->review_source].comments_visible = false;
  if (b->kind == BUFFER_SCRATCH) {
    buffer_free(b);
    buffer_scratch(b);
    clamp_panes(e, dead);
    set_status(e, "scratch");
    return true;
  }
  if (save && save_modified_file(e, b) != 0) {
    if (b->chat) set_status(e, "save failed; C-c k discards chat");
    return false;
  }

  int next = previous_real_buffer(e, dead);
  if (next < 0 || next == dead) next = ensure_scratch(e);
  if (next < 0) return set_status(e, "scratch failed"), false;
  remove_buffer(e, dead, next);
  set_status(e, "killed");
  return true;
}

static int cmd_kill_buffer(edit_state * e, int key) {
  (void) key;
  if (kill_buffer(e, active_pane(e)->buffer, true)) refresh_buffer_list(e);
  return 0;
}

#ifdef EDIT_COMPLETION
static int cmd_kill_chat(edit_state * e, int key) {
  (void) key;
  if (!active_buffer(e)->chat) return set_status(e, "select a chat buffer first"), 0;
  if (kill_buffer(e, active_pane(e)->buffer, false)) refresh_buffer_list(e);
  return 0;
}
#endif

static int selected_buffer(edit_state * e) {
  size_t line;
  size_t col;
  pos_line_col(active_buffer(e), active_pane(e)->cursor, &line, &col);
  (void) col;
  int n = 0;
  for (int i = 0; i < e->n_buffers; i++) {
    if (e->buffers[i].kind == BUFFER_LIST) continue;
    if (n++ == (int) line - 1) return i;
  }
  return -1;
}

// Each list row refers to one live buffer. Kill from the end so later indices stay valid.
static int buffer_list_key(edit_state *e, int key) {
  if (key == 'x') {
    int killed = 0, failed = 0;
    for (int i = e->n_buffers - 1; i >= 0; i--) {
      if (!e->buffers[i].kill_mark) continue;
      if (kill_buffer(e, i, true)) killed++;
      else failed++;
    }
    if (killed) {
      refresh_buffer_list(e);
      buffer *list = active_buffer(e);
      pane *p = active_pane(e);
      p->cursor = p->cursor == buffer_len(list) ? prev_line(list, p->cursor) : line_start(list, p->cursor);
      p->preferred_col = SIZE_MAX;
    }
    if (failed) set_status(e, "%d killed, %d still marked (could not close)", killed, failed);
    else if (killed) set_status(e, "killed %d buffer%s", killed, killed == 1 ? "" : "s");
    else set_status(e, "no buffers marked");
    return 0;
  }
  int id = selected_buffer(e);
  if (key == KEY_ENTER) return switch_to_buffer(e, id);
  if (key != 'k' && key != 'u') return set_status(e, "buffers: k mark, u unmark, x execute"), 0;
  if (id < 0) return set_status(e, "no buffer on this line"), 0;
  e->buffers[id].kill_mark = key == 'k';
  refresh_buffer_list(e);
  pane *p = active_pane(e);
  size_t next = next_line(active_buffer(e), p->cursor);
  if (next < buffer_len(active_buffer(e))) p->cursor = next;
  p->preferred_col = SIZE_MAX;
  return 0;
}

static int cmd_buffer_list(edit_state * e, int key) {
  (void)key;
  int list = list_buffer(e);
  if (list < 0) {
    if (!reserve_buffer_slot(e, e->n_buffers)) return set_status(e, "cannot allocate buffer"), 0;
    list = e->n_buffers;
    if (buffer_blank_kind(&e->buffers[list], "*buffers*", BUFFER_LIST)) return set_status(e, "cannot open buffer list"), 0;
    e->n_buffers++;
  }
  refresh_buffer_list(e);
  pane *p = active_pane(e);
  if (p->buffer != list) {
    leave_pane_buffer(e);
    if (active_buffer(e)->kind != BUFFER_HELP) p->return_buffer = p->buffer;
    p->buffer = list;
    p->wrap = 0;
    p->cursor = p->top = p->left_col = 0;
    p->preferred_col = SIZE_MAX;
    p->mark_active = p->mouse_mark = false;
  }
  set_status(e, "buffers: k mark, u unmark, x execute");
  return 0;
}

// Exact paths take precedence over short names, then unique prefixes.
static int match_buffer(edit_state *e, const char *name) {
  int exact = -1, prefix = -1;
  bool path = strchr(name, '/') != NULL;
  size_t len = strlen(name);
  for (int i = 0; i < e->n_buffers; i++) {
    buffer *b = &e->buffers[i];
    if (b->kind == BUFFER_LIST) continue;
    if (!strcmp(b->path, name)) return i;
    const char *label = path ? b->path : file_name(b->path);
    if (!strcmp(label, name)) exact = exact == -1 ? i : -2;
    if (!strncmp(label, name, len)) prefix = prefix == -1 ? i : -2;
  }
  return exact == -1 ? prefix : exact;
}

static void set_switch_name(edit_state *e, int id, bool full_path) {
  const char *path = e->buffers[id].path, *name = file_name(path);
  if (full_path || match_buffer(e, name) != id) name = path;
  snprintf(e->find_path, sizeof(e->find_path), "%s", name);
  e->find_pos = e->find_len = strlen(e->find_path);
}

static int switch_dispatch(edit_state *e, int key) {
  prompt_slot s;
  active_prompt_slot(e, &s);
  if (key != KEY_ENTER && key != KEY_CTRL('i')) {
    prompt_edit(e, &s, key);
    return 0;
  }
  int id = e->find_len ? match_buffer(e, e->find_path) : e->switch_default;
  if (id < 0) return set_footer(e, id == -2 ? "ambiguous buffer; type more or use its full path" : "no matching buffer"), 0;
  clear_prompt_mark(e);
  e->footer[0] = 0;
  if (key == KEY_CTRL('i')) {
    set_switch_name(e, id, strchr(e->find_path, '/') != NULL);
    return 0;
  }
  e->switch_default = -1;
  return switch_to_buffer(e, id);
}

static int cmd_cycle_buffer(edit_state * e, int key) {
  int next = next_hidden_buffer(e, active_pane(e)->buffer);
  (void) key;
  if (next < 0) next = next_real_buffer(e, active_pane(e)->buffer);
  if (next < 0) return set_status(e, "no buffer"), 0;
  if (e->n_buffers - (list_buffer(e) >= 0) <= 2) return switch_to_buffer(e, next);
  if (e->find_prompt) find_close_created_pane(e);
  e->chat_save_as = false;
  e->find_prompt = false;
  e->switch_default = next;
  set_switch_name(e, next, false);
  e->prompt_overflow = NULL;
  e->prompt_mark_text = e->find_path;
  e->prompt_mark_active = true;
  e->prompt_mark = 0;
  e->footer[0] = 0;
  return 0;
}

static int search_move(edit_state * e, bool reverse, bool skip_current) {
  pane * p = active_pane(e);
  buffer * b = active_buffer(e);
  size_t start = 0;
  size_t end = 0;
  size_t from = p->cursor;
  int rc;

  if (e->search_len == 0) return set_status(e, "no search"), 0;
  if (reverse) {
    if (skip_current && from > 0) from--;
    rc = buffer_search_back(b, from, e->search, &start, &end);
    if (rc == 0)
      rc = buffer_search_back(b, buffer_len(b), e->search, &start, &end);
  } else {
    if (skip_current && from < buffer_len(b)) from++;
    rc = buffer_search(b, from, e->search, &start, &end);
    if (rc == 0)
      rc = buffer_search(b, 0, e->search, &start, &end);
  }
  if (rc == 1) {
    p->cursor = start;
    p->preferred_col = SIZE_MAX;
    set_status(e, "match %s", e->search);
  } else {
    set_status(e, "%s", (rc == 0) ? "no match" : "search failed");
  }
  return 0;
}

static bool search_navigation_key(int key) {
  return arrow_key(key) || key == KEY_CTRL('b') || key == KEY_CTRL('f') ||
    key == KEY_CTRL('p') || key == KEY_CTRL('n') || key == KEY_CTRL('a') ||
    key == KEY_CTRL('e') || key == KEY_CTRL('v') || key == KEY_CTRL('l') ||
    key == KEY_META('b') || key == KEY_META('f') || key == KEY_META('n') ||
    key == KEY_META('p') || key == KEY_META('v') || key == KEY_META('<') ||
    key == KEY_META('>');
}

static int cmd_search_dir(edit_state * e, bool reverse) {
  e->search_prompt = true;
  e->prompt_overflow = NULL;
  e->search_reverse = reverse;
  e->search_reuse = e->search_len > 0;
  e->search_pos = e->search_len;
  clear_prompt_mark(e);
  set_status(e, "%ssearch: %s", reverse ? "r" : "", e->search);
  return 0;
}

static int cmd_search(edit_state * e, int key) {
  (void) key;
  return cmd_search_dir(e, false);
}

static int cmd_reverse_search(edit_state * e, int key) {
  (void) key;
  return cmd_search_dir(e, true);
}

static void replace_clear(edit_state * e) {
  bool active = e->replace_phase != 0;
  e->replace_phase = 0;
  e->replace_len = 0;
  e->replace_pos = 0;
  e->replace[0] = '\0';
  if (active) {
    e->search_len = 0;
    e->search_pos = 0;
    e->search[0] = '\0';
  }
}

static int replace_find(edit_state * e, size_t from) {
  size_t start = 0;
  size_t end = 0;
  int rc = buffer_search(active_buffer(e), from, e->search, &start, &end);
  if (rc == 1) {
    active_pane(e)->cursor = start;
    active_pane(e)->preferred_col = SIZE_MAX;
    e->replace_start = start;
    e->replace_end = end;
    e->replace_phase = REPLACE_QUERY;
    set_status(e, "replace? Space yes, n no, ! all");
  } else {
    replace_clear(e);
    set_status(e, "%s", (rc == 0) ? "done" : "search failed");
  }
  return 0;
}

static size_t replace_next_from(size_t start, size_t end, size_t len) {
  size_t from = start + len;
  return (from == start && end == start) ? from + 1 : from;
}

static int replace_one(edit_state * e, unsigned group, size_t * next) {
  size_t start = e->replace_start;
  size_t end = e->replace_end;
  edit_delete(e, start, end, group, true);
  if (edit_insert(e, start, e->replace, e->replace_len, group, true) != 0)
    return set_status(e, "replace failed"), -1;
  active_pane(e)->cursor = start + e->replace_len;
  *next = replace_next_from(start, end, e->replace_len);
  clear_mark(e);
  return 0;
}

static int replace_all(edit_state * e) {
  buffer * b = active_buffer(e);
  unsigned group = ++b->history_group;
  size_t next = e->replace_start;
  int n = 0;
  do {
    if (replace_one(e, group, &next) != 0) return 0;
    n++;
  } while (buffer_search(b, next, e->search, &e->replace_start, &e->replace_end) == 1);
  replace_clear(e);
  set_status(e, "replaced %d", n);
  return 0;
}

static int cmd_replace(edit_state * e, int key) {
  e->prompt_overflow = NULL;
  if (read_only_buffer(active_buffer(e))) return set_status(e, "read only"), 0;
  e->search_len = 0;
  e->search_pos = 0;
  e->search[0] = '\0';
  replace_clear(e);
  e->replace_phase = REPLACE_SEARCH;
  clear_prompt_mark(e);
  set_status(e, "replace: ");
  (void) key;
  return 0;
}

static int start_input(edit_state * e, int prompt) {
  e->input_prompt = prompt;
  e->prompt_overflow = NULL;
  e->footer[0] = '\0';
  e->input_len = e->input_pos = 0;
  e->input_text[0] = '\0';
  clear_prompt_mark(e);
  prompt_slot slot;
  active_prompt_slot(e, &slot);
  set_status(e, "%s", slot.label);
  return 0;
}

static int cmd_goto_line(edit_state * e, int key) {
  (void) key;
  return start_input(e, INPUT_LINE);
}

// Align the first match on each selected line, changing only its leading padding.
static int cmd_align_regexp(edit_state * e, int key) {
  pane * p = active_pane(e);
  buffer * b = active_buffer(e);
  size_t start, end;
  bool submit = e->input_prompt == INPUT_ALIGN;
  e->input_prompt = INPUT_NONE;
  if (read_only_buffer(b)) return set_status(e, "read only"), 0;
  if (!region_range(p, &start, &end)) return set_status(e, "select a region to align"), 0;
#ifdef EDIT_COMPLETION
  if (b->chat && (start < b->chat_start || chat_busy(b->chat)))
    return set_status(e, "transcript is read only"), 0;
#endif
  if (!submit) return start_input(e, INPUT_ALIGN);
  if (!e->input_len) return set_status(e, "empty regexp"), 0;

  size_t lines = 1, count = 0, target = 0;
  for (size_t i = start; i < end; i++) lines += buffer_at(b, i) == '\n';
  struct padding { size_t start, match, col; } * gaps = calloc(lines, sizeof(*gaps));
  if (!gaps) return set_status(e, "cannot align"), 0;
  for (size_t pos = start; pos < end;) {
    size_t stop = pos, match, after;
    while (stop < end && buffer_at(b, stop) != '\n') stop++;
    int found = buffer_search_range(b, pos, stop, e->input_text, &match, &after);
    if (found < 0) return free(gaps), set_status(e, "cannot align"), 0;
    if (found && match < stop && after <= stop) {
      size_t gap = match;
      while (gap > pos && (buffer_at(b, gap - 1) == ' ' || buffer_at(b, gap - 1) == '\t')) gap--;
      size_t col = visual_col(e, b, line_start(b, pos), gap);
      gaps[count++] = (struct padding){gap, match, col};
      if (col + 1 > target) target = col + 1;
    }
    pos = stop + 1;
  }
  if (!count) return free(gaps), set_status(e, "no matches"), 0;
  char * spaces = malloc(target);
  if (!spaces) return free(gaps), set_status(e, "cannot align"), 0;
  memset(spaces, ' ', target);

  // Work backwards so each saved match stays valid as later lines change.
  size_t tail = buffer_len(b) - end;
  bool forward = p->cursor == end;
  unsigned group = ++b->history_group;
  set_status(e, "aligned");
  while (count) {
    struct padding gap = gaps[--count];
    size_t pos = gap.start, col = gap.col;
    while (pos < gap.match) {
      size_t next = col + char_width(e, b, pos, col);
      if (next > target) break;
      col = next;
      pos++;
    }
    if (edit_delete(e, pos, gap.match, group, true) != 0 ||
        edit_insert(e, pos, spaces, target - col, group, true) != 0) {
      set_status(e, "cannot align");
      break;
    }
  }
  end = buffer_len(b) - tail;
  p->cursor = forward ? end : start;
  p->mark = forward ? start : end;
  p->preferred_col = SIZE_MAX;
  free(spaces);
  free(gaps);
  (void) key;
  return 0;
}

static int cmd_print(edit_state * e, int key) {
  static const struct { const char * open, * message_end, * value_end; } forms[] = {
    [PYTHON] = {"print(\"", "\", flush=True)", ": \", %s, flush=True)"},
    [JS] = {"console.log(\"", "\");", ":\", %s);"},
    [C] = {"fputs(\"", "\\n\", stderr);", ": %s\\n\", (%s));"},
    [CPP] = {"std::cerr << \"", "\" << std::endl;", ": \" << (%s) << std::endl;"},
    [FORTRAN] = {"PRINT *, \"", "\"", ": \", %s"}
  };
  buffer * b = active_buffer(e);
  if (read_only_buffer(b)) return set_status(e, "read only"), 0;
  const char * name = file_name(b->path);
  enum code_mode lang = code_mode(b);
  if (!forms[lang].open) return set_status(e, "no print template for %s", name), 0;

  bool variable = key == 'v', location = key == 'e';
  const char * format = "%d";
  if (variable) {
    if (!e->input_prompt) return start_input(e, INPUT_VARIABLE);
    if (strpbrk(e->input_text, "\r\n")) return set_footer(e, "enter a single line"), 0;
    if (e->input_prompt == INPUT_VARIABLE) {
      if (!e->input_len) return set_footer(e, "enter a variable"), 0;
      memcpy(e->print_variable, e->input_text, e->input_len + 1);
      if (lang == C) return start_input(e, INPUT_C_FORMAT);
    } else if (e->input_len) format = e->input_text;
    e->input_prompt = INPUT_NONE;
  }

  pane * p = active_pane(e);
  output text = {0};
  size_t pos = p->cursor, start = line_start(b, pos), end = line_end(b, pos);
  // Use the line's existing indentation. On an empty line, inherit the surrounding block.
  if (pos == start)
    while (pos < end && isblank((unsigned char)buffer_at(b, pos))) pos++;
  if (start == end && start) {
    size_t col = natural_indent(e, b, lang, start - 1, start);
    for (size_t i = 0; i < col; i++) out_s(&text, " ");
  }
  out_s(&text, variable && lang == C ? "fprintf(stderr, \"" : forms[lang].open);
  const char * label = location ? name : variable ? e->print_variable : "";
  for (; *label; label++) {
    if (*label == '"') out_s(&text, lang == FORTRAN ? "\"" : "\\");
    if (*label == '\\' && lang != FORTRAN) out_s(&text, "\\");
    if (*label == '%' && variable && lang == C) out_s(&text, "%");
    out_add(&text, label, 1);
  }
  if (location) {
    size_t line, col;
    pos_line_col(b, pos, &line, &col);
    out_f(&text, " Line %zu: ", line);
  }
  size_t point = text.len;
  if (!variable) out_s(&text, forms[lang].message_end);
  else if (lang == C) out_f(&text, forms[lang].value_end, format, e->print_variable);
  else out_f(&text, forms[lang].value_end, e->print_variable);
  if (edit_insert(e, pos, text.data, text.len, ++b->history_group, true) == 0) {
    p->cursor = pos + (variable ? text.len : point);
    p->preferred_col = SIZE_MAX;
    clear_mark(e);
    set_status(e, "inserted print");
  }
  free(text.data);
  return 0;
}

static bool parse_goto_line(edit_state * e, size_t * line) {
  if (e->input_len == 0) return false;
  for (size_t i = 0; i < e->input_len; i++)
    if (! isdigit((unsigned char) e->input_text[i])) return false;
  char * end = NULL;
  errno = 0;
  unsigned long long n = strtoull(e->input_text, &end, 10);
  if (end == e->input_text || *end != '\0' || n == 0) return false;
  *line = errno == ERANGE ? SIZE_MAX : (size_t) n;
  return true;
}

static size_t goto_line_pos(buffer * b, size_t line) {
  size_t pos = 0;
  for (size_t l = 1; l < line && pos < buffer_len(b); l++) pos = next_line(b, pos);
  return pos;
}

static int goto_submit(edit_state * e) {
  size_t line;
  if (! parse_goto_line(e, &line)) {
    e->input_prompt = INPUT_NONE;
    return set_status(e, "bad line"), 0;
  }
  pane * p = active_pane(e);
  p->cursor = goto_line_pos(active_buffer(e), line);
  p->preferred_col = SIZE_MAX;
  e->input_prompt = INPUT_NONE;
  e->comment_prompt = false;
  set_status(e, "goto line %zu", line);
  return 0;
}

static int cmd_cancel(edit_state * e, int key) {
  e->chat_save_as = false;
  e->prompt_overflow = NULL;
  input_clear(e);
  if (e->command_prompt) {
    if (e->command_list) *active_pane(e) = e->command_return;
    e->command_list = false;
    e->command_prompt = false;
    e->prefix = 0;
    clear_prompt_mark(e);
    set_status(e, "cancel");
    return 0;
  }
  if (active_buffer(e)->kind == BUFFER_HELP || active_buffer(e)->kind == BUFFER_LIST) {
    e->find_mkdir_prompt = false;
    int previous = active_pane(e)->return_buffer;
    if (previous < 0 || previous >= e->n_buffers || e->buffers[previous].kind == BUFFER_HELP ||
        e->buffers[previous].kind == BUFFER_LIST) previous = ensure_scratch(e);
    switch_to_buffer(e, previous);
  }
  if (e->find_mkdir_prompt) {
    e->find_mkdir_prompt = false;
    e->find_prompt = true;
    clear_prompt_mark(e);
    set_status(e, "find file: %s", e->find_path);
    (void) key;
    return 0;
  }
  if (e->comment_prompt && e->comment_started_review) {
    buffer *source = &e->buffers[e->comment_source];
    if (!source->dirty && !source->n_comments) {
      review_clear(source);
      e->review_expand_pending = false;
      sync_review(e);
      for (int i = 0; i < e->n_buffers; i++) {
        if (e->buffers[i].kind == BUFFER_REVIEW && e->buffers[i].review_source == e->comment_source) {
          remove_buffer(e, i, e->comment_source);
          refresh_buffer_list(e);
          break;
        }
      }
    }
  }
  bool find = e->find_prompt;
  e->prefix = 0;
  e->search_prompt = false;
  e->search_reuse = false;
  e->search_len = 0;
  e->search_pos = 0;
  e->search[0] = '\0';
  replace_clear(e);
  e->find_mkdir_prompt = false;
  e->find_prompt = false;
  if (find) find_close_created_pane(e);
  e->command_prompt = false;
  e->run_prompt = false;
  e->input_prompt = INPUT_NONE;
  e->comment_prompt = false;
  e->quit_confirm = false;
  clear_mark(e);
  clear_prompt_mark(e);
  set_status(e, "cancel");
  (void) key;
  return 0;
}

static int layout_find_pane(edit_state * e, int node, int pane_i) {
  layout_node * n = &e->layout_nodes[node];
  if (n->split == LAYOUT_LEAF) return n->pane == pane_i ? node : -1;
  int found = layout_find_pane(e, n->first, pane_i);
  return found >= 0 ? found : layout_find_pane(e, n->second, pane_i);
}

static bool layout_find_parent(edit_state * e, int node, int child, int * parent) {
  layout_node * n = &e->layout_nodes[node];
  if (n->split == LAYOUT_LEAF) return false;
  if (n->first == child || n->second == child) {
    *parent = node;
    return true;
  }
  return layout_find_parent(e, n->first, child, parent) ||
    layout_find_parent(e, n->second, child, parent);
}

static int layout_copy(edit_state * e, layout_node out[LAYOUT_MAX], int * n, int node) {
  int at = (*n)++;
  out[at] = e->layout_nodes[node];
  if (out[at].split != LAYOUT_LEAF) {
    out[at].first = layout_copy(e, out, n, out[at].first);
    out[at].second = layout_copy(e, out, n, out[at].second);
  }
  return at;
}

static void layout_compact(edit_state * e) {
  layout_node nodes[LAYOUT_MAX];
  int n = 0;
  int root = layout_copy(e, nodes, &n, e->layout_root);
  memcpy(e->layout_nodes, nodes, sizeof(nodes));
  e->layout_root = root;
  e->n_layout_nodes = n;
}

static void layout_shift_panes(edit_state * e, int from, int delta) {
  for (int i = 0; i < e->n_layout_nodes; i++)
    if (e->layout_nodes[i].split == LAYOUT_LEAF && e->layout_nodes[i].pane >= from)
      e->layout_nodes[i].pane += delta;
}

static void layout_one_pane(edit_state * e) {
  e->layout_nodes[0] = (layout_node){LAYOUT_LEAF, 0, -1, -1};
  e->n_layout_nodes = 1;
  e->layout_root = 0;
  e->layout = LAYOUT_ROWS;
}

static int split_pane(edit_state * e, int layout) {
  pane_rect r = pane_area(e, e->active_pane);
  if (e->n_panes >= PANE_MAX ||
      (layout == LAYOUT_ROWS && r.rows < 4) ||
      (layout == LAYOUT_COLS && r.cols < 8)) {
    set_status(e, "cannot split");
    return 0;
  }
  int at = e->active_pane + 1;
  layout_compact(e);
  int leaf = layout_find_pane(e, e->layout_root, e->active_pane);
  if (leaf < 0 || e->n_layout_nodes + 2 > LAYOUT_MAX)
    return set_status(e, "cannot split"), 0;
  int first = e->n_layout_nodes++;
  int second = e->n_layout_nodes++;
  memmove(e->panes + at + 1, e->panes + at,
          (size_t) (e->n_panes - at) * sizeof(pane));
  e->panes[at] = e->panes[e->active_pane];
  layout_shift_panes(e, at, 1);
  e->layout_nodes[first] = (layout_node){LAYOUT_LEAF, e->active_pane, -1, -1};
  e->layout_nodes[second] = (layout_node){LAYOUT_LEAF, at, -1, -1};
  e->layout_nodes[leaf] = (layout_node){layout, -1, first, second};
  e->n_panes++;
  e->layout = layout;
  set_status(e, "split");
  return 0;
}

static int cmd_split(edit_state * e, int key) {
  split_pane(e, LAYOUT_ROWS);
  (void) key;
  return 0;
}

static int cmd_split_cols(edit_state * e, int key) {
  split_pane(e, LAYOUT_COLS);
  (void) key;
  return 0;
}

static int cmd_other_pane(edit_state * e, int key) {
  save_pane_state(e);
  if (e->n_panes > 1) e->active_pane = (e->active_pane + 1) % e->n_panes;
  refresh_buffer_list(e);
  set_status(e, (e->n_panes > 1) ? "other pane" : "one pane");
  (void) key;
  return 0;
}

static int cmd_close_pane(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  save_pane_state(e);
  if (e->n_panes <= 1) {
    set_status(e, "one pane");
    (void) key;
    return 0;
  }
  if (b->kind == BUFFER_REVIEW && b->review_source >= 0)
    e->buffers[b->review_source].comments_visible = false;
  int leaf = layout_find_pane(e, e->layout_root, e->active_pane);
  int parent = -1;
  int grand = -1;
  if (leaf < 0 || ! layout_find_parent(e, e->layout_root, leaf, &parent))
    return set_status(e, "one pane"), 0;
  int sibling = e->layout_nodes[parent].first == leaf ?
    e->layout_nodes[parent].second : e->layout_nodes[parent].first;
  if (parent == e->layout_root) e->layout_root = sibling;
  else if (layout_find_parent(e, e->layout_root, parent, &grand)) {
    if (e->layout_nodes[grand].first == parent) e->layout_nodes[grand].first = sibling;
    else e->layout_nodes[grand].second = sibling;
  }
  memmove(e->panes + e->active_pane, e->panes + e->active_pane + 1,
          (size_t) (e->n_panes - e->active_pane - 1) * sizeof(pane));
  e->n_panes--;
  layout_shift_panes(e, e->active_pane + 1, -1);
  if (e->active_pane >= e->n_panes) e->active_pane = e->n_panes - 1;
  layout_compact(e);
  set_status(e, "close pane");
  (void) key;
  return 0;
}

static int cmd_one_pane(edit_state * e, int key) {
  for (int i = 0; i < e->n_buffers; i++)
    if (e->buffers[i].kind == BUFFER_REVIEW && active_buffer(e)->kind != BUFFER_REVIEW &&
        e->buffers[i].review_source >= 0) e->buffers[e->buffers[i].review_source].comments_visible = false;
  save_pane_state(e);
  e->panes[0] = *active_pane(e);
  e->n_panes = 1;
  e->active_pane = 0;
  layout_one_pane(e);
  set_status(e, "one pane");
  (void) key;
  return 0;
}

static const char HELP_TEXT[] =
  "edit help\n"
  "\n"
  "Movement\n"
  "  Arrow keys, C-b, C-f, C-p, C-n  move by character or line\n"
  "  Esc f, Esc b                      move by word\n"
  "  C-a, C-e                          line start and end (visible when wrapped)\n"
  "  C-v, Esc v                        page down and up\n"
  "  Esc n, Esc p                      move 10 lines down and up\n"
  "  Esc <, Esc >                      file start and end\n"
  "  Esc g g                           goto line\n"
  "  Esc q                             fill paragraph\n"
  "\n"
  "Editing\n"
  "  Enter/Tab indent code. Shift-Tab dedents.\n"
  "  Esc ; comments or uncomments selected lines.\n"
  "  Backspace, Esc Delete             delete previous character or word\n"
  "  C-d, Esc d                        delete next character or word\n"
  "  C-k                               cut to end of line\n"
  "  C-o                               insert newline after point\n"
  "  C-t                               transpose characters\n"
  "  C-x C-p                           select all\n"
  "  Esc U                             uppercase word forward\n"
  "  C-x +, C-x _, C-x )               larger, smaller, default font (app)\n"
  "  C-space, C-w, Esc w               mark, cut region, copy region\n"
  "  C-y, Esc y                        paste clipboard/kill, cycle paste\n"
  "  C-q                               insert next key literally\n"
  "  C-/, C-_, C-x u                   undo\n"
  "  C-x r                             redo\n"
#ifdef EDIT_COMPLETION
  "  M-x chat-completion               stream code completion (any key cancels)\n"
  "  M-x chat-score-region             score selection or three visible rows\n"
  "  M-x chat-clear-scores             clear token probability highlights\n"
#endif
  "  C-c x                             run shell command\n"
  "  C-c C-r                           toggle read only\n"
  "  C-c C-w                           cycle overflow / character / word wrap\n"
  "  C-c i / C-c e / C-c v             insert message / location / variable print\n"
  "  C-c C-e                           start suggested changes\n"
  "  C-c c, C-c d                      create/edit and delete comment\n"
  "  C-c ]                             show or hide comments\n"
  "  C-c C-a, C-c r                    accept or reject all changes\n"
  "\n"
  "Search\n"
  "  C-s, C-r                          search forward and reverse\n"
  "  C-c a                             align a regexp in the selected region\n"
  "  invalid regex                     search as literal text\n"
  "  C-s/C-r again                     repeat search\n"
  "  Esc %                             query replace\n"
  "  Enter                             accept search\n"
  "  C-g                               cancel\n"
  "\n"
  "Files and buffers\n"
  "  C-x C-f                           find file\n"
  "  Tab                               complete file prompt\n"
  "  C-x C-s                           save file\n"
  "  C-x b                             switch buffer (choose by name with 3 or more)\n"
  "  C-x C-b                           list buffers: k mark to kill, u unmark, x execute\n"
  "  C-x k                             kill buffer\n"
  "\n"
  "Panes/windows\n"
  "  C-x 2, C-x 3                      split rows and columns\n"
  "  C-x o                             other pane\n"
  "  C-x 0, C-x 1                      close pane and one pane\n"
  "\n"
  "Quit/debug\n"
  "  C-x C-c                           quit\n"
  "  Esc r                             record debug log\n"
  "\n"
  "Named commands\n"
  "  M-x (or Esc x)                    run a command by name\n"
  "  Tab / Tab Tab                     complete / list matching commands\n"
#ifdef EDIT_COMPLETION
  "  chat-open / chat-new              open a right-hand chat / start another\n"
  "  chat-clear / chat-save-as         clear context / save at a chosen path\n"
  "  chat-annotate                     suggest annotations for the selection or containing function\n"
  "  Enter / Shift+Enter / C-g         send draft / insert newline / stop chat generation\n"
  "  C-c p / C-c n                     previous / next chat section\n"
  "  C-c k                             kill chat without saving\n"
#endif
  "  toggle-syntax-highlighting        toggle colors in the current buffer\n"
  "  toggle-spell-checking             toggle spelling in the current buffer\n"
  "  spell-correct-word (M-$)          choose correction; i adds word\n"
  "  spell-add-word                    save word to personal dictionary\n"
  "\n"
  "Help\n"
  "  C-h                               show this help\n";

static int cmd_help(edit_state * e, int key) {
  int h = help_buffer(e);
  (void) key;
  e->prefix = 0;
  e->find_prompt = false;
  e->command_prompt = false;
  e->run_prompt = false;
  e->input_prompt = INPUT_NONE;
  e->search_prompt = false;
  replace_clear(e);
  e->footer[0] = '\0';
  if (h < 0) {
    if (!reserve_buffer_slot(e, e->n_buffers)) return set_status(e, "cannot allocate buffer"), 0;
    h = e->n_buffers++;
  }
  if (buffer_set_text(&e->buffers[h], "*help*", BUFFER_HELP, HELP_TEXT) != 0)
    return set_status(e, "help failed"), 0;
  if (active_pane(e)->buffer != h && active_buffer(e)->kind != BUFFER_LIST) active_pane(e)->return_buffer = active_pane(e)->buffer;
  save_pane_state(e);
  active_pane(e)->buffer = h;
  active_pane(e)->cursor = 0;
  active_pane(e)->top = 0;
  active_pane(e)->preferred_col = SIZE_MAX;
  active_pane(e)->mark_active = false;
  set_status(e, "help");
  refresh_buffer_list(e);
  return 0;
}

static int cmd_quit(edit_state * e, int key) {
  for (int i = 0; i < e->n_buffers; i++)
    if (e->buffers[i].kind == BUFFER_FILE && e->buffers[i].dirty && ! e->quit_confirm) {
      e->quit_confirm = true;
      set_status(e, "%s modified. C-x C-c again to quit", file_name(e->buffers[i].path));
      (void) key;
      return 0;
    }
  run_poll(e, true);
  if (session_enabled() && session_save(e)) return set_status(e, "session snapshot failed; quit cancelled"), 0;
  e->quit = true;
  (void) key;
  return 0;
}

static int cmd_fresh_session(edit_state * e, int key) {
  char path[PATH_SIZE];
  if (session_path(path, sizeof(path), false) == 0 && unlink(path) && errno != ENOENT)
    return set_status(e, "cannot clear session"), 0;
  buffer scratch = {0};
  if (buffer_scratch(&scratch)) return set_status(e, "cannot create scratch"), 0;
  spell_cancel(e);
  buffers_free(e);
  kill_ring_free(e);
  memset(e->kill_ring, 0, sizeof(e->kill_ring));
  e->n_kills = e->kill_head = 0;
  e->buffers[0] = scratch;
  memset(e->panes, 0, sizeof(e->panes));
  e->panes[0].preferred_col = SIZE_MAX;
  e->n_buffers = e->n_panes = e->n_layout_nodes = 1;
  e->layout_root = e->active_pane = 0;
  e->layout_nodes[0] = (layout_node){LAYOUT_LEAF, 0, -1, -1};
  e->spell.live = true;
  e->spell.failed = false;
  e->find_home = true;
  e->search_len = e->search_pos = 0;
  e->search[0] = 0;
  set_status(e, "fresh session");
  (void)key;
  return 0;
}

static int cmd_toggle_session_restore(edit_state * e, int key) {
  char path[PATH_SIZE];
  bool enabled = session_enabled();
  if (edit_home_path(path, sizeof(path), "session-disabled", true))
    return set_status(e, "cannot save session preference"), 0;
  int rc;
  if (enabled) {
    int fd = open(path, O_WRONLY | O_CREAT, 0600);
    rc = fd < 0 ? -1 : close(fd);
  } else rc = unlink(path);
  set_status(e, rc ? "cannot save session preference" : "session restoration %s", enabled ? "off" : "on");
  (void)key;
  return 0;
}

static int cmd_toggle_syntax_highlighting(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  b->highlighting_off = !b->highlighting_off;
  buffer_invalidate_render(b);
  set_status(e, "syntax highlighting %s", b->highlighting_off ? "off" : "on");
  (void) key;
  return 0;
}

// Send only hex-encoded labels; the app returns a numbered choice and request ID.
static void spell_native_menu(edit_state * e) {
  spell_state * s = &e->spell;
  output o = {0};
  out_f(&o, "\x1b]777;spell;%u", s->request);
  for (int i = -1; i < s->n_choices; i++) {
    const unsigned char * text = (const unsigned char *)(i < 0 ? s->word : s->choices[i]);
    out_s(&o, ";");
    for (; *text; text++) out_f(&o, "%02x", *text);
  }
  out_s(&o, "\a");
  terminal_write(o.data, o.len);
  free(o.data);
}

static int spell_cancel(edit_state * e) {
  spell_state * s = &e->spell;
  bool restore = s->choosing && !s->native;
  if (s->preview_pane >= 0 && s->preview_pane < e->n_panes &&
      pane_buffer(e, &e->panes[s->preview_pane])->kind == BUFFER_SPELL) {
    e->active_pane = s->preview_pane;
    cmd_close_pane(e, 0);
  }
  s->preview_pane = -1;
  if (restore && s->origin_pane < e->n_panes) {
    e->active_pane = s->origin_pane;
    *active_pane(e) = s->origin;
  }
  s->word[0] = 0;
  if (s->native && s->choosing && !s->n_choices) spell_native_menu(e);
  s->choosing = false;
  for (int i = 0; i < s->n_choices; i++) free(s->choices[i]);
  s->n_choices = s->choice = 0;
  e->prefix = 0;
  e->footer[0] = 0;
  return 0;
}

static int cmd_toggle_spell_checking(edit_state * e, int key) {
  buffer * b = active_buffer(e);
  b->spelling_off = !b->spelling_off;
  if (!b->spelling_off && e->spell.failed) {
    e->spell.failed = false;
    if (e->spell.cache)
      for (int i = 0; i < SPELL_CACHE_SIZE; i++) e->spell.cache[i].result = 0;
  }
  set_status(e, "spell checking %s", b->spelling_off ? "off" : "on");
  (void)key;
  return 0;
}

// Capture a current prose word; the saved revision protects asynchronous corrections.
static int spell_target(edit_state * e) {
  spell_state * s = &e->spell;
  buffer * b = active_buffer(e);
  pane * p = active_pane(e);
  if (b->kind != BUFFER_FILE && b->kind != BUFFER_SCRATCH)
    return set_status(e, "no prose word here"), 0;
  size_t start = line_start(b, p->cursor), len = line_end(b, p->cursor) - start;
  char * line = malloc(len + 1);
  grammar_span * spans = malloc((len ? len : 1) * sizeof(*spans));
  if (!line || !spans) { free(line); free(spans); return 0; }
  for (size_t i = 0; i < len; i++) line[i] = buffer_at(b, start + i);
  line[len] = 0;
  grammar g = e->grammar;
  grammar_state(&g, syntax_before(b, start));
  int count = grammar_highlight(&g, b->path, line, len, spans, len < INT_MAX ? (int)len : INT_MAX);
  bool found = false;
  for (size_t offset = 0; offset < len;) {
    size_t end, word = spell_token(line, len, &offset, &end);
    if (word >= end || end - word >= sizeof(s->word) ||
        p->cursor < start + word || p->cursor > start + end) continue;
    if (!spell_prose_word(line, spans, count, word, end)) break;
    memcpy(s->word, line + word, end - word);
    s->word[end - word] = 0;
    s->start = start + word; s->end = start + end;
    s->origin = *p; s->revision = b->revision;
    s->origin_pane = e->active_pane;
    found = true;
    break;
  }
  free(line); free(spans);
  if (!found) set_status(e, "no prose word here");
  return found;
}

static void spell_show_choices(edit_state * e) {
  spell_state * s = &e->spell;
  if (!s->choosing) return;
  if (e->buffers[s->origin.buffer].revision != s->revision) {
    spell_cancel(e);
    set_status(e, "word changed; check again"); return;
  }
  if (s->preview_pane < 0) {
    spell_word * w = spell_lookup(e, s->word, strlen(s->word));
    if (!w || !w->result) return;
    if (w->result == 1) {
      spell_cancel(e);
      set_status(e, w->result == 1 ? "word is spelled correctly" : "no spelling suggestions"); return;
    }
    char * copy = _dup(w->suggestions ? w->suggestions : "");
    if (!copy) return;
    char * next = copy;
    while (next && s->n_choices < 9) {
      char * word = next;
      next = strchr(word, ',');
      if (next) *next++ = 0;
      while (*word == ' ') word++;
      size_t n = strlen(word);
      while (n && word[n-1] == ' ') word[--n] = 0;
      if (n && n < SPELL_WORD_SIZE) s->choices[s->n_choices++] = _dup(word);
    }
    free(copy);
    if (s->native) {
      spell_native_menu(e);
      s->choosing = false;
      return;
    }
    int preview = -1;
    for (int i = 0; i < e->n_buffers; i++) if (e->buffers[i].kind == BUFFER_SPELL) preview = i;
    if (e->rows < 5 || e->n_panes >= PANE_MAX || (preview < 0 && !reserve_buffer_slot(e, e->n_buffers))) {
      spell_cancel(e);
      set_status(e, "not enough room for spelling preview"); return;
    }
    if (preview < 0) preview = e->n_buffers++;
    layout_compact(e);
    int root = e->n_layout_nodes++, leaf = e->n_layout_nodes++;
    e->layout_nodes[root] = (layout_node){LAYOUT_ROWS, -1, e->layout_root, leaf};
    e->layout_nodes[leaf] = (layout_node){LAYOUT_LEAF, e->n_panes, -1, -1};
    e->layout_root = root;
    s->preview_pane = e->n_panes++;
    e->panes[s->preview_pane] = (pane){.buffer = preview, .preferred_col = SIZE_MAX};
    e->active_pane = s->preview_pane;
  }
  output text = {0};
  out_f(&text, "Spelling: %s\n\nArrows choose; Enter or 1-9 replaces; i adds word; Esc/C-g cancels\n\n", s->word);
  size_t cursor = text.len;
  if (!s->n_choices) out_s(&text, "No spelling suggestions; press i to add word\n");
  for (int i = 0; i < s->n_choices; i++) {
    if (i == s->choice) cursor = text.len;
    out_f(&text, "%s %d  %s\n", i == s->choice ? ">" : " ", i + 1, s->choices[i]);
  }
  pane * preview = &e->panes[s->preview_pane];
  buffer_set_text(pane_buffer(e, preview), "*spelling*", BUFFER_SPELL, text.data);
  preview->cursor = cursor;
  preview->preferred_col = SIZE_MAX;
  free(text.data);
  set_status(e, "spelling: arrows, Enter, 1-9; i adds word; Esc/C-g cancel");
}

static int cmd_spell_correct_word(edit_state * e, int key) {
  if (e->spell.adding) return set_status(e, "dictionary save in progress"), 0;
  if (e->spell.choosing || e->spell.n_choices) spell_cancel(e);
  e->spell.word[0] = 0;
  e->spell.native = key == KEY_SPELL_MENU;
  if (read_only_buffer(active_buffer(e))) return set_status(e, "read only"), 0;
  if (!spell_target(e) || !spell_start(e)) { e->spell.word[0] = 0; return 0; }
  e->spell.choosing = true;
  e->spell.choice = 0;
  if (!spell_lookup(e, e->spell.word, strlen(e->spell.word))) {
    spell_cancel(e);
    return set_status(e, "checker busy; try again"), 0;
  }
  set_status(e, "checking %s (Esc/C-g cancels)", e->spell.word);
  spell_show_choices(e);
  (void)key;
  return 0;
}

static int cmd_spell_add_word(edit_state * e, int key) {
  if (e->spell.adding) return set_status(e, "dictionary save in progress"), 0;
  if (e->spell.choosing || e->spell.n_choices) spell_cancel(e);
  if (!spell_target(e) || !spell_start(e)) return 0;
  spell_word * w = spell_lookup(e, e->spell.word, strlen(e->spell.word));
  if (!w) return set_status(e, "checker busy; try again"), 0;
  w->result = 0;
  e->spell.adding = true;
  set_status(e, "saving %s to personal dictionary", e->spell.word);
  (void)key;
  return 0;
}

static int spell_choice_key(edit_state * e, int key) {
  spell_state * s = &e->spell;
  if (key == KEY_ESC || key == KEY_CTRL('g')) {
    spell_cancel(e);
    return set_status(e, "cancel"), 0;
  }
  if (key == 'i') {
    if (!s->word[0] || s->origin_pane >= e->n_panes ||
        e->panes[s->origin_pane].buffer != s->origin.buffer ||
        e->buffers[s->origin.buffer].revision != s->revision) {
      spell_cancel(e);
      return set_status(e, "word changed; check again"), 0;
    }
    if (s->native) {
      e->active_pane = s->origin_pane;
      *active_pane(e) = s->origin;
    }
    spell_cancel(e);
    return cmd_spell_add_word(e, key);
  }
  if (!s->n_choices) return 0;
  if (key == KEY_CTRL('x')) { e->prefix = key; return 0; }
  if (e->prefix == KEY_CTRL('x')) {
    e->prefix = 0;
    if (key == 'o') return cmd_other_pane(e, key);
    if (key == '0') return spell_cancel(e);
    return 0;
  }
  if (key == KEY_CTRL('v')) return cmd_page_down(e, key);
  if (key == KEY_META('v')) return cmd_page_up(e, key);
  if (e->active_pane != s->preview_pane && !s->native) {
    if (key == KEY_UP) return cmd_up(e, key);
    if (key == KEY_DOWN) return cmd_down(e, key);
    if (key == KEY_LEFT) return cmd_left(e, key);
    if (key == KEY_RIGHT) return cmd_right(e, key);
  }
  if (key == KEY_UP || key == KEY_DOWN) {
    s->choice = (s->choice + (key == KEY_UP ? s->n_choices - 1 : 1)) % s->n_choices;
    spell_show_choices(e);
    return 0;
  }
  if (key >= '1' && key < '1' + s->n_choices) s->choice = key - '1';
  else if (key != KEY_ENTER) return 0;
  char * replacement = _dup(s->choices[s->choice]);
  size_t start = s->start, end = s->end;
  unsigned long revision = s->revision;
  if (s->native) {
    if (s->origin_pane >= e->n_panes || e->panes[s->origin_pane].buffer != s->origin.buffer ||
        e->buffers[s->origin.buffer].revision != revision) {
      free(replacement);
      spell_cancel(e);
      return set_status(e, "word changed; check again"), 0;
    }
    e->active_pane = s->origin_pane;
    *active_pane(e) = s->origin;
  }
  spell_cancel(e);
  buffer * b = active_buffer(e);
  if (b->revision != revision || read_only_buffer(b)) {
    free(replacement);
    return set_status(e, "word changed; check again"), 0;
  }
  unsigned group = ++b->history_group;
  if (replacement && edit_delete(e, start, end, group, true) == 0 &&
      edit_insert(e, start, replacement, strlen(replacement), group, true) == 0) {
    active_pane(e)->cursor = start + strlen(replacement);
    active_pane(e)->preferred_col = SIZE_MAX;
    clear_mark(e);
    set_status(e, "spelling corrected");
  }
  free(replacement);
  return 0;
}

static int cmd_execute_extended_command(edit_state * e, int key) {
  e->command_prompt = true;
  e->command_tab = e->command_list = false;
  e->command_len = e->command_pos = 0;
  e->command[0] = '\0';
  e->prompt_overflow = NULL;
  e->footer[0] = '\0';
  clear_prompt_mark(e);
  set_status(e, "M-x (Tab completes; Tab twice lists commands)");
  (void) key;
  return 0;
}

// Stream one undoable edit while leaving the next input event for normal dispatch.
bool edit_stream_open(edit_state *e, edit_stream *s) {
  buffer *b = active_buffer(e);
  if (b->chat || read_only_buffer(b) || (b->kind != BUFFER_FILE && b->kind != BUFFER_SCRATCH)) {
    set_status(e, "select an editable source buffer");
    return false;
  }
  pane *p = active_pane(e);
  *s = (edit_stream){e, b, file_name(b->path), buffer_len(b), p->cursor,
                     p->mark_active ? p->mark : p->cursor, p->cursor, ++b->history_group};
  return true;
}

bool edit_stream_write(edit_stream *s, const char *text, size_t len) {
  edit_state *e = s->editor;
  if (session_closing || window_changed || input_wait(e, 0, false) ||
      active_buffer(e) != s->document || buffer_changed(s->document)) return false;
  if (len) {
    pane *p = active_pane(e);
    size_t mark = p->mark;
    if (edit_insert(e, s->insert_at, text, len, s->group, true) != 0) return false;
    p->mark = mark;
    s->insert_at += len;
    render(e);
  }
  return true;
}

#ifdef EDIT_COMPLETION
static int cmd_score_region(edit_state *e, int key) {
  (void)key;
  buffer *b = active_buffer(e);
  if (b->chat || (b->kind != BUFFER_FILE && b->kind != BUFFER_SCRATCH))
    return set_status(e, "select a source buffer"), 0;
  pane *p = active_pane(e);
  size_t start, end;
  if (!region_range(p, &start, &end)) {
    if (p->wrap) {
      size_t width = pane_wrap_width(e, p);
      size_t row = visual_row_at_cursor(e, p, width);
      start = visual_row_prev(e, p, row, width);
      end = visual_row_next(e, p, visual_row_next(e, p, row, width), width);
    } else {
      start = prev_line(b, p->cursor);
      end = next_line(b, next_line(b, p->cursor));
    }
    if (start == end) return set_status(e, "no text to score"), 0;
    p->cursor = start;
    p->mark = end;
    p->mark_active = true;
    p->mouse_mark = false;
    p->wrap_end = 0;
    p->preferred_col = SIZE_MAX;
  }
  score_region((edit_stream){.editor = e, .document = b}, start, end);
  return 0;
}

static int cmd_clear_scores(edit_state * e, int key) {
  (void) key;
  buffer_set_scores(active_buffer(e), NULL, 0);
  set_status(e, "score highlights cleared");
  return 0;
}

#include "chat_editor.inc"
#endif

static binding bindings[] = {
  {{KEY_LEFT, 0}, 1, cmd_left, "backward-char"},
  {{KEY_RIGHT, 0}, 1, cmd_right, "forward-char"},
  {{KEY_UP, 0}, 1, cmd_up, "previous-line"},
  {{KEY_DOWN, 0}, 1, cmd_down, "next-line"},
  {{KEY_CTRL('b'), 0}, 1, cmd_left, "backward-char"},
  {{KEY_CTRL('f'), 0}, 1, cmd_right, "forward-char"},
  {{KEY_CTRL('p'), 0}, 1, cmd_up, "previous-line"},
  {{KEY_CTRL('n'), 0}, 1, cmd_down, "next-line"},
  {{KEY_CTRL('l'), 0}, 1, cmd_recenter, "recenter"},
  {{KEY_CTRL('v'), 0}, 1, cmd_page_down, "page-down"},
  {{KEY_META('b'), 0}, 1, cmd_word_back, "backward-word"},
  {{KEY_META('f'), 0}, 1, cmd_word_forward, "word-forward"},
  {{KEY_META('U'), 0}, 1, cmd_upper_word, "upper-word"},
  {{KEY_META('u'), 0}, 1, cmd_upper_word, "upper-word"},
  {{KEY_META('d'), 0}, 1, cmd_delete_word_forward, "delete-word-forward"},
  {{KEY_META(KEY_BACKSPACE), 0}, 1, cmd_delete_word_back, "delete-word-back"},
  {{KEY_META('n'), 0}, 1, cmd_down_10, "down-10"},
  {{KEY_META('p'), 0}, 1, cmd_up_10, "up-10"},
  {{KEY_META('q'), 0}, 1, cmd_fill_paragraph, "fill-paragraph"},
  {{KEY_META(';'), 0}, 1, cmd_comment_region, "comment-region"},
  {{KEY_META('v'), 0}, 1, cmd_page_up, "page-up"},
  {{KEY_META('%'), 0}, 1, cmd_replace, "replace"},
  {{KEY_META('g'), 'g'}, 2, cmd_goto_line, "goto-line"},
  {{KEY_META('w'), 0}, 1, cmd_copy_region, "copy-region"},
  {{KEY_META('y'), 0}, 1, cmd_yank_pop, "yank-pop"},
  {{KEY_META('<'), 0}, 1, cmd_file_start, "beginning-of-buffer"},
  {{KEY_META('>'), 0}, 1, cmd_file_end, "end-of-buffer"},
  {{KEY_CTRL('a'), 0}, 1, cmd_line_start, "beginning-of-line"},
  {{KEY_CTRL('e'), 0}, 1, cmd_line_end, "end-of-line"},
  {{KEY_CTRL('d'), 0}, 1, cmd_delete_next, "delete-next"},
  {{KEY_CTRL('k'), 0}, 1, cmd_kill_line, "kill-line"},
  {{KEY_CTRL('o'), 0}, 1, cmd_open_line, "open-line"},
  {{KEY_CTRL('t'), 0}, 1, cmd_transpose, "transpose"},
  {{KEY_CTRL(' '), 0}, 1, cmd_mark, "mark"},
  {{KEY_CTRL('w'), 0}, 1, cmd_cut_region, "cut-region"},
  {{KEY_CTRL('y'), 0}, 1, cmd_yank, "yank"},
  {{KEY_BACKSPACE, 0}, 1, cmd_backspace, "backspace"},
  {{KEY_CTRL('h'), 0}, 1, cmd_help, "help"},
  {{KEY_CTRL('i'), 0}, 1, cmd_indent, "tab"},
  {{KEY_BACKTAB, 0}, 1, cmd_indent, "dedent"},
  {{KEY_ENTER, 0}, 1, cmd_insert, "newline"},
  {{KEY_CTRL('g'), 0}, 1, cmd_cancel, "cancel"},
  {{KEY_CTRL('q'), 0}, 1, cmd_quote, "quote"},
  {{KEY_CTRL('r'), 0}, 1, cmd_reverse_search, "reverse-search"},
  {{KEY_CTRL('s'), 0}, 1, cmd_search, "search"},
  {{KEY_CTRL('_'), 0}, 1, cmd_undo, "undo"},
#ifdef EDIT_COMPLETION
  {{0,0}, 0, cmd_complete, "chat-completion"},
  {{0,0}, 0, cmd_score_region, "chat-score-region"},
  {{0,0}, 0, cmd_clear_scores, "chat-clear-scores"},
  {{0,0}, 0, cmd_chat_annotate, "chat-annotate"},
  {{CHAT_OPEN,0}, 0, chat_command, "chat-open"},
  {{CHAT_NEW,0}, 0, chat_command, "chat-new"},
  {{CHAT_CLEAR,0}, 0, chat_command, "chat-clear"},
  {{0,0}, 0, chat_save_as_cmd, "chat-save-as"},
  {{CHAT_SEND,0}, 0, chat_command, "chat-send"},
  {{KEY_CTRL('c'),'p'}, 2, chat_command, "chat-previous"},
  {{KEY_CTRL('c'),'n'}, 2, chat_command, "chat-next"},
  {{KEY_CTRL('c'),'k'}, 2, cmd_kill_chat, "chat-kill"},
#endif
  {{KEY_CTRL('c'), 'i'}, 2, cmd_print, "simple-print"},
  {{KEY_CTRL('c'), 'e'}, 2, cmd_print, "print-location"},
  {{KEY_CTRL('c'), 'v'}, 2, cmd_print, "print-variable"},
  {{KEY_CTRL('c'), KEY_CTRL('e')}, 2, cmd_suggested, "suggested"},
  {{KEY_CTRL('c'), 'c'}, 2, cmd_comment, "comment"},
  {{KEY_CTRL('c'), 'd'}, 2, cmd_delete_comment, "delete-comment"},
  {{KEY_CTRL('c'), ']'}, 2, cmd_comments, "comments"},
  {{KEY_CTRL('c'), 'a'}, 2, cmd_align_regexp, "align-regexp"},
  {{KEY_CTRL('c'), KEY_CTRL('a')}, 2, cmd_accept_all, "accept-all"},
  {{KEY_CTRL('c'), 'r'}, 2, cmd_reject_all, "reject-all"},
  {{KEY_CTRL('c'), KEY_CTRL('r')}, 2, cmd_toggle_read_only, "toggle-read-only"},
  {{KEY_CTRL('c'), KEY_CTRL('w')}, 2, cmd_toggle_wrap, "toggle-word-wrap"},
  {{KEY_CTRL('c'), 'x'}, 2, cmd_run, "shell-command"},
  {{KEY_CTRL('x'), KEY_CTRL('p')}, 2, cmd_select_all, "select-all"},
  {{KEY_CTRL('x'), '+'}, 2, cmd_font_size, "increase-font-size"},
  {{KEY_CTRL('x'), '='}, 2, cmd_font_size, "increase-font-size"},
  {{KEY_CTRL('x'), '-'}, 2, cmd_font_size, "decrease-font-size"},
  {{KEY_CTRL('x'), '_'}, 2, cmd_font_size, "decrease-font-size"},
  {{KEY_CTRL('x'), ')'}, 2, cmd_font_size, "reset-font-size"},
  {{KEY_CTRL('x'), '0'}, 2, cmd_close_pane, "close-pane"},
  {{KEY_CTRL('x'), '1'}, 2, cmd_one_pane, "one-pane"},
  {{KEY_CTRL('x'), '2'}, 2, cmd_split, "split"},
  {{KEY_CTRL('x'), '3'}, 2, cmd_split_cols, "split-cols"},
  {{KEY_CTRL('x'), 'b'}, 2, cmd_cycle_buffer, "cycle-buffer"},
  {{KEY_CTRL('x'), KEY_CTRL('b')}, 2, cmd_buffer_list, "buffer-list"},
  {{KEY_CTRL('x'), KEY_CTRL('f')}, 2, cmd_find_file, "find-file"},
  {{KEY_CTRL('x'), 'k'}, 2, cmd_kill_buffer, "kill-buffer"},
  {{KEY_CTRL('x'), 'o'}, 2, cmd_other_pane, "other-pane"},
  {{KEY_CTRL('x'), 'r'}, 2, cmd_redo, "redo"},
  {{KEY_CTRL('x'), KEY_CTRL('s')}, 2, cmd_save, "save-buffer"},
  {{KEY_CTRL('x'), 'u'}, 2, cmd_undo, "undo"},
  {{KEY_CTRL('x'), KEY_CTRL('c')}, 2, cmd_quit, "save-buffers-kill-terminal"},
  {{KEY_META('x'), 0}, 1, cmd_execute_extended_command, "execute-extended-command"},
  {{0, 0}, 0, cmd_fresh_session, "fresh-session"},
  {{0, 0}, 0, cmd_toggle_session_restore, "toggle-session-restore"},
  {{0, 0}, 0, cmd_toggle_syntax_highlighting, "toggle-syntax-highlighting"},
  {{0, 0}, 0, cmd_toggle_spell_checking, "toggle-spell-checking"},
  {{KEY_META('$'), 0}, 1, cmd_spell_correct_word, "spell-correct-word"},
  {{0, 0}, 0, cmd_spell_add_word, "spell-add-word"},
};

// Complete command names, then reuse the cancellable help view for the full list.
static int command_dispatch(edit_state * e, int key) {
  if (key == KEY_ESC) return cmd_cancel(e, key);
  if (key == KEY_ENTER) {
    for (size_t i = 0; i < sizeof(bindings) / sizeof(*bindings); i++) {
      binding * b = &bindings[i];
      if (strcmp(e->command, b->name)) continue;
      if (e->command_list) *active_pane(e) = e->command_return;
      e->command_list = false;
      e->command_prompt = false;
      clear_prompt_mark(e);
      if (b->fn != cmd_quit) e->quit_confirm = false;
      if (b->fn != cmd_recenter && active_pane(e)->recenter)
        active_pane(e)->recenter = -1;
      return b->fn(e, b->keys[b->n_keys == 2 ? 1 : 0]);
    }
    return set_footer(e, "no such command: %s", e->command), 0;
  }
  if (key == KEY_CTRL('v')) return cmd_page_down(e, key);
  if (key == KEY_META('v')) return cmd_page_up(e, key);
  if (key == KEY_CTRL('i')) {
    e->footer[0] = '\0';
    output list = {0};
    const char * first = NULL;
    size_t common = 0;
    int matches = 0;
    out_s(&list, "Commands (C-v/M-v scroll; Enter runs; Esc/C-g cancel)\n\n");
    for (size_t i = 0; i < sizeof(bindings) / sizeof(*bindings); i++) {
      const char * name = bindings[i].name;
      if (strncmp(name, e->command, e->command_len)) continue;
      bool duplicate = false;
      for (size_t j = 0; j < i; j++)
        if (!strcmp(name, bindings[j].name)) duplicate = true;
      if (duplicate) continue;
      if (!first) first = name, common = strlen(name);
      else while (common && strncmp(first, name, common)) common--;
      matches++;
      out_f(&list, "  %s\n", name);
    }
    if (!matches) set_footer(e, "no matching commands");
    else if (e->command_tab) {
      if (!e->command_list) e->command_return = *active_pane(e);
      e->command_list = true;
      cmd_help(e, key);
      e->command_prompt = true;
      if (active_buffer(e)->kind == BUFFER_HELP)
        buffer_set_text(active_buffer(e), "*commands*", BUFFER_HELP, list.data);
      else e->command_list = false;
    } else {
      memcpy(e->command, first, common);
      e->command[common] = '\0';
      e->command_len = e->command_pos = common;
      clear_prompt_mark(e);
    }
    e->command_tab = true;
    free(list.data);
    return 0;
  }
  e->command_tab = false;
  prompt_slot s = {"M-x ", e->command, &e->command_len,
                   &e->command_pos, sizeof(e->command)};
  prompt_edit(e, &s, key);
  return 0;
}

static int find_dispatch(edit_state * e, int key) {
  e->footer[0] = '\0';
#ifdef EDIT_COMPLETION
  if (e->chat_save_as) {
    if (key == KEY_ENTER) return chat_save_path(e);
    prompt_slot slot;
    if (active_prompt_slot(e,&slot)) prompt_edit(e,&slot,key);
    return 0;
  }
#endif
  if (key == KEY_ENTER) return clear_prompt_mark(e), open_find_path(e);
  if (key == KEY_CTRL('i')) return find_complete(e, true);
  prompt_slot s = {e->chat_save_as ? "save chat as: " : "find file: ", e->find_path, &e->find_len,
                   &e->find_pos, sizeof(e->find_path)};
  if (prompt_edit(e, &s, key) && e->find_pane >= 0) find_complete(e, false);
  set_status(e, "find file: %s", e->find_path);
  return 0;
}

static int find_mkdir_dispatch(edit_state * e, int key) {
  if (key == 'n' || key == 'N') {
    e->find_mkdir_prompt = false;
    e->find_prompt = true;
    clear_prompt_mark(e);
    return set_status(e, "create canceled"), 0;
  }
  if (key != 'y' && key != 'Y')
    return set_status(e, "Create directory %s? y/n", e->find_mkdir_dir), 0;
  if (mkdir_p(e->find_mkdir_dir) != 0) {
    e->find_mkdir_prompt = false;
    e->find_prompt = true;
    clear_prompt_mark(e);
    return set_status(e, "create directory failed"), 0;
  }
  char path[PATH_SIZE];
  snprintf(path, sizeof(path), "%s", e->find_mkdir_target);
  e->find_mkdir_prompt = false;
  e->find_prompt = false;
  clear_prompt_mark(e);
  find_close_created_pane(e);
  return switch_to_path(e, path);
}

static int run_dispatch(edit_state * e, int key) {
  if (key == KEY_CTRL('g')) return cmd_cancel(e, key);
  if (key == KEY_ENTER) return clear_prompt_mark(e), run_submit(e);
  prompt_slot s = {"run: ", e->run_cmd, &e->run_len,
                   &e->run_pos, sizeof(e->run_cmd)};
  if (key == KEY_CTRL('i')) {
    e->footer[0] = '\0';
    return run_complete(e, &s);
  }
  prompt_edit(e, &s, key);
  set_status(e, "run: %s", e->run_cmd);
  return 0;
}

static int input_dispatch(edit_state * e, int key) {
  if (key == KEY_ENTER) {
    clear_prompt_mark(e);
    if (e->input_prompt == INPUT_ALIGN) return cmd_align_regexp(e, key);
    return e->input_prompt == INPUT_LINE ? goto_submit(e) : cmd_print(e, 'v');
  }
  prompt_slot s;
  active_prompt_slot(e, &s);
  prompt_edit(e, &s, key);
  set_status(e, "%s%s", s.label, s.text);
  return 0;
}

static int search_dispatch(edit_state * e, int key) {
  if (key == KEY_CTRL('g')) return cmd_cancel(e, key);
  if (e->search_reuse && search_navigation_key(key)) {
    e->search_prompt = false;
    e->search_reuse = false;
    return dispatch(e, key);
  }
  if (key == KEY_CTRL('s') || key == KEY_CTRL('r')) {
    bool reverse = key == KEY_CTRL('r');
    bool skip = e->search_reuse;
    e->search_reverse = reverse;
    search_move(e, reverse, skip);
    e->search_reuse = true;
    return 0;
  }
  if (key == KEY_ENTER) {
    search_move(e, e->search_reverse, false);
    e->search_prompt = false;
    e->search_reuse = false;
    clear_prompt_mark(e);
    return 0;
  }
  if (e->search_reuse &&
      (key == KEY_CTRL('y') || key == KEY_PASTE_START || (key >= 32 && key < 127))) {
    e->search_len = 0;
    e->search_pos = 0;
    e->search[0] = '\0';
    e->search_reuse = false;
  }
  prompt_slot s = {e->search_reverse ? "rsearch: " : "search: ", e->search,
                   &e->search_len, &e->search_pos, sizeof(e->search)};
  if (prompt_edit(e, &s, key)) e->search_reuse = false;
  set_status(e, "%ssearch: %s", e->search_reverse ? "r" : "", e->search);
  return 0;
}

static int replace_dispatch(edit_state * e, int key) {
  if (key == KEY_CTRL('g')) return cmd_cancel(e, key);
  if (e->replace_phase == REPLACE_SEARCH) {
    if (key == KEY_ENTER) {
      if (e->search_len == 0) return set_status(e, "no search"), 0;
      e->replace_phase = REPLACE_WITH;
      clear_prompt_mark(e);
      set_status(e, "with: %s", e->replace);
      return 0;
    }
    prompt_slot s = {"replace: ", e->search, &e->search_len,
                     &e->search_pos, sizeof(e->search)};
    prompt_edit(e, &s, key);
    set_status(e, "replace: %s", e->search);
    return 0;
  }
  if (e->replace_phase == REPLACE_WITH) {
    if (key == KEY_ENTER) return clear_prompt_mark(e), replace_find(e, active_pane(e)->cursor);
    prompt_slot s = {"with: ", e->replace, &e->replace_len,
                     &e->replace_pos, sizeof(e->replace)};
    prompt_edit(e, &s, key);
    set_status(e, "with: %s", e->replace);
    return 0;
  }
  if (key == '!') return replace_all(e);
  if (key == ' ') {
    size_t next = 0;
    if (replace_one(e, ++active_buffer(e)->history_group, &next) != 0) return 0;
    return replace_find(e, next);
  }
  if (key == 'n') {
    size_t next = e->replace_end > e->replace_start ? e->replace_end : e->replace_start + 1;
    return replace_find(e, next);
  }
  set_status(e, "replace? Space yes, n no, ! all");
  return 0;
}

static int dispatch_key(edit_state * e, int key) {
  // The selector shortcut also works while the message area is accepting input.
  prompt_slot s;
  bool modal = active_prompt_slot(e, &s) || e->find_prompt || e->find_mkdir_prompt ||
               e->replace_phase || (e->spell.choosing && !e->spell.native);
  if (modal && e->prefix == KEY_CTRL('x') && key == KEY_CTRL('b')) {
    if (e->spell.choosing) spell_cancel(e);
    e->switch_default = -1;
    e->find_mkdir_prompt = false;
    e->footer[0] = 0;
    cmd_cancel(e, 0);
    return cmd_buffer_list(e, key);
  }
  if (modal && (!e->find_prompt || e->find_mkdir_prompt) && !(e->spell.choosing && !e->spell.native)) {
    if (!e->prefix && key == KEY_CTRL('x')) {
      e->prefix = key;
      return 0;
    }
    if (e->prefix == KEY_CTRL('x')) e->prefix = 0;
  }
  if (e->spell.choosing && !e->spell.native) return spell_choice_key(e, key);
  sync_review(e);
  bool shifted_enter = key == KEY_SHIFT_ENTER;
  if (shifted_enter) key = KEY_ENTER;
  int keys[2] = {key, 0};
  int n_keys = 1;
  if (key == KEY_ENTER && e->prompt_overflow && active_prompt_slot(e, &s) &&
      e->prompt_overflow == s.text)
    return set_footer(e, "input too long; edit or cancel"), 0;

#ifdef EDIT_COMPLETION
  if (key == KEY_CTRL('g') && !active_prompt_slot(e,&s) && active_buffer(e)->chat && chat_stop(e,active_buffer(e)))
    return set_status(e,"chat canceled"),0;
#endif
  if (e->switch_default >= 0) {
    if (key != KEY_CTRL('g')) return action_other(e), switch_dispatch(e, key);
    e->switch_default = -1;
    e->footer[0] = 0;
    e->prompt_overflow = NULL;
    clear_prompt_mark(e);
    return set_status(e, "cancel"), 0;
  }
  if (key == KEY_CTRL('g') && !modal && e->run_pid && active_buffer(e)->kind == BUFFER_RUN)
    return run_poll(e, true), 0;
  if (key == KEY_CTRL('g') || (key == KEY_ESC && active_buffer(e)->kind == BUFFER_HELP))
    return action_other(e), cmd_cancel(e, key);
  if (e->command_prompt) return command_dispatch(e, key);
  if (key == KEY_CTRL('h')) return action_other(e), cmd_help(e, key);
  if (e->find_mkdir_prompt) return action_other(e), find_mkdir_dispatch(e, key);
  if (e->find_prompt && e->prefix == 0 && active_buffer(e)->kind == BUFFER_FIND &&
      ((key >= 32 && key < 127) || key == KEY_BACKSPACE || key == KEY_PASTE_START ||
       key == KEY_CTRL('i') || key == KEY_CTRL('y'))) {
    save_pane_state(e);
    e->active_pane = e->find_origin_pane;
    return action_other(e), find_dispatch(e, key);
  }
  if (e->find_prompt && active_buffer(e)->kind != BUFFER_FIND &&
      key != KEY_CTRL('x') && e->prefix != KEY_CTRL('x'))
    return action_other(e), find_dispatch(e, key);
  if (e->run_prompt) return action_other(e), run_dispatch(e, key);
  if (e->input_prompt) return action_other(e), input_dispatch(e, key);
  if (e->comment_prompt) return action_other(e), comment_dispatch(e, key);
  if (e->replace_phase) return action_other(e), replace_dispatch(e, key);
  if (e->search_prompt) return action_other(e), search_dispatch(e, key);
#ifdef EDIT_COMPLETION
  if (!e->prefix && key == KEY_ENTER && !shifted_enter && active_buffer(e)->chat)
    return action_other(e), chat_command(e, CHAT_SEND);
#endif

  if (e->prefix == 0 && active_buffer(e)->kind == BUFFER_REVIEW &&
      ((key >= 32 && key < 256) || key == KEY_BACKSPACE || key == KEY_CTRL('d') ||
       key == KEY_CTRL('y') || key == KEY_PASTE_START)) {
    buffer * review = active_buffer(e);
    size_t text_pos;
    int index = review_comment_at(review, active_pane(e)->cursor, &text_pos);
    if (index >= 0 && review->review_source >= 0 && review->review_source < e->n_buffers &&
        begin_comment(e, review->review_source, index, text_pos))
      return comment_dispatch(e, key);
  }

  if (e->prefix) {
    keys[0] = e->prefix;
    keys[1] = key;
    n_keys = 2;
    e->prefix = 0;
    if (keys[0] == KEY_CTRL('q')) return action_other(e), cmd_literal(e, key);
  } else if (key == KEY_CTRL('x') || key == KEY_CTRL('c') || key == KEY_META('g')) {
    action_other(e);
    e->prefix = key;
    set_status(e, key == KEY_CTRL('x') ? "C-x" : key == KEY_CTRL('c') ? "C-c" : "M-g");
    return 0;
  }

  for (size_t i = 0; i < sizeof(bindings) / sizeof(bindings[0]); i++)
    if (bindings[i].n_keys == n_keys && bindings[i].keys[0] == keys[0] &&
        bindings[i].keys[1] == keys[1]) {
      command_fn fn = bindings[i].fn;
      if (active_pane(e)->mouse_mark &&
          (fn == cmd_left || fn == cmd_right || fn == cmd_up || fn == cmd_down ||
           fn == cmd_word_back || fn == cmd_word_forward || fn == cmd_line_start ||
           fn == cmd_line_end || fn == cmd_file_start || fn == cmd_file_end ||
           fn == cmd_page_up || fn == cmd_page_down || fn == cmd_up_10 || fn == cmd_down_10 ||
           fn == cmd_goto_line)) clear_mark(e);
      if (fn != cmd_quit) e->quit_confirm = false;
      if (fn != cmd_recenter && active_pane(e)->recenter)
        active_pane(e)->recenter = -1;
      int rc = fn(e, key);
      if (fn != cmd_kill_line && fn != cmd_cut_region &&
          fn != cmd_yank && fn != cmd_yank_pop)
        action_other(e);
      return rc;
    }

  if ((n_keys == 1) && (key >= 32) && (key < 127)) {
    e->quit_confirm = false;
    if (active_pane(e)->recenter) active_pane(e)->recenter = -1;
    action_other(e);
    return cmd_insert(e, key);
  }
  return 0;
}

static int dispatch(edit_state * e, int key) {
  pane * p = active_pane(e);
  int buffer = p->buffer;
  int wrap = p->wrap;
  int rc = dispatch_key(e, key);
  if (p->cursor != p->wrap_end || p->buffer != buffer || p->wrap != wrap)
    p->wrap_end = 0;
  return rc;
}

static int tui(const char * path) {
  edit_state e;
  char open_path[PATH_SIZE];
  bool scratch = path == NULL;
  init_state(&e);
  e.find_home = path == NULL;
  e.n_buffers = 1;
  e.n_panes = 1;
  e.panes[0].buffer = 0;
  e.panes[0].cursor = 0;
  e.panes[0].preferred_col = SIZE_MAX;
  set_status(&e, "%s", DEFAULT_STATUS);

  if (! scratch) {
    if (path_absolute(path, open_path, sizeof(open_path)) != 0) {
      fprintf(stderr, "edit: path too long or unavailable: %s\n", path);
      return 1;
    }
    if (directory_path(open_path)) {
      if (chdir(open_path) != 0) {
        fprintf(stderr, "edit: cannot open %s\n", path);
        return 1;
      }
      scratch = true;
    }
  }

  int restored = path == NULL && session_enabled() ? session_restore(&e) : 0;
  load_grammar(&e);
  if (restored == 1) {
    set_status(&e, "session restored");
  } else if (scratch) {
    if (buffer_scratch(&e.buffers[0]) != 0) {
      fprintf(stderr, "edit: cannot open scratch\n");
      buffers_free(&e);
      return 1;
    }
  } else if (buffer_load(&e.buffers[0], open_path) != 0) {
    fprintf(stderr, "edit: cannot open %s\n", path);
    return 1;
  } else {
    e.panes[0].wrap = e.buffers[0].chat ? 2 : default_wrap(open_path);
    if (e.buffers[0].chat) e.panes[0].cursor = buffer_len(&e.buffers[0]);
    int resumed = buffer_resume_edits(&e.buffers[0]);
    if (resumed == 1) set_status(&e, "edits conflict: source changed");
    else if (resumed == 2) set_status(&e, "resumed suggested changes");
    recent_save(open_path);
  }
  if (raw_on(&e) != 0) {
    fprintf(stderr, "edit: raw mode failed\n");
    buffers_free(&e);
    return 1;
  }
  if (restored < 0) set_status(&e, "session unreadable; starting fresh");
  session_closing = 0;
  struct sigaction close_action = {0};
  close_action.sa_handler = session_close_signal;
  sigemptyset(&close_action.sa_mask);
  sigaction(SIGHUP, &close_action, NULL);
  sigaction(SIGTERM, &close_action, NULL);
  struct sigaction resize_action = {0};
  resize_action.sa_handler = window_resized;
  sigemptyset(&resize_action.sa_mask);
  sigaction(SIGWINCH, &resize_action, NULL);
  const char * start = "\x1b[?1049h\x1b[?1007h\x1b[?1002h\x1b[?1006h"
    "\x1b[?2004h\x1b[38;2;224;224;224m"
    "\x1b[48;2;32;32;32m\x1b[2 q\x1b[?12l";
  terminal_write(start, strlen(start));

  e.spell.live = true;
  int last_wheel = 0;
  bool stalled = false;
  long long wheel_started = 0;
  while (! e.quit && !session_closing) {
    window_changed = 0;
    run_poll(&e, false);
    auto_reload(&e);
#ifdef EDIT_COMPLETION
    bool chatting = false;
    for (int i = 0; i < e.n_buffers; i++)
      if (e.buffers[i].chat && chat_tick(&e, i)) chatting = true;
#endif
    buffer * edited = active_buffer(&e);
    if (active_pane(&e)->cursor < edited->spelling_start || active_pane(&e)->cursor > edited->spelling_end)
      edited->spelling_editing = false;
    spell_service(&e, false);
    e.spell.frame++;
    long long frame_start = monotonic_ms();
    render(&e);
    long long frame_ms = monotonic_ms() - frame_start;
    e.spell.redraw = false;
    spell_service(&e, true);
    if (e.spell.redraw) continue;
    int timeout = status_timeout(&e);
    if (e.run_pid && e.run_fd < 0 && (timeout < 0 || timeout > 40)) timeout = 40;
#ifdef EDIT_COMPLETION
    if (chatting && (timeout < 0 || timeout > 40)) timeout = 40;
#endif
    for (int i = 0; i < e.n_panes; i++) {
      buffer * b = pane_buffer(&e, &e.panes[i]);
      long long delay = 250 - (now_ms() - b->edited_ms);
      if (!e.spell.failed && !b->spelling_off && (b->kind == BUFFER_FILE || b->kind == BUFFER_SCRATCH) &&
          delay > 0 && (timeout < 0 || delay < timeout)) timeout = (int)delay;
    }
    if (e.spell.pid && (e.spell.pending >= 0 || e.spell.config_stage < 2) &&
        (timeout < 0 || timeout > 250)) timeout = 250;
    if (search_highlight_active(&e) && (timeout < 0 || SEARCH_BLINK_MS < timeout))
      timeout = SEARCH_BLINK_MS;
    // Terminals send wheel ticks without a finger-up event. After a slow frame,
    // drain only already queued repeats. At an edge, wait for a different input
    // or the next background deadline without painting another identical frame.
    bool slow = last_wheel && monotonic_ms() - wheel_started >= WHEEL_FRAME_MS;
    long long deadline = monotonic_ms() + timeout;
    key_event ev;
    for (;;) {
      long long waiting = monotonic_ms();
      bool stale = slow && input_wait(&e, 0, false);
      ev = read_key_event(&e, timeout);
      if (!ev.wheel || ev.key != last_wheel ||
          (!stale && (!stalled || monotonic_ms() - waiting >= WHEEL_IDLE_MS))) break;
      if (timeout >= 0 && (timeout = (int)(deadline - monotonic_ms())) <= 0) {
        ev.key = -1;
        ev.wheel = false;
        break;
      }
    }
    last_wheel = 0;
    stalled = false;
    status_expire(&e);
    const char * action = "ignored";
    int key = ev.key;
    if (e.debug_log != NULL) {
      debug_log_key(&e, &ev, "before");
      debug_log_state(&e, "before");
    }

    if (key == KEY_SPELL_PICK) {
      if (e.spell.native && e.spell.request == ev.spell_request && e.spell.word[0])
        spell_choice_key(&e, ev.spell_choice ? '0' + ev.spell_choice : 'i');
      key = -1;
    }
    if (ev.wheel) {
      e.mouse_down = false;
      if (!e.comment_prompt) clear_mark(&e);
    }
    if (key == KEY_MOUSE && ev.mouse_button == 3) {
      mouse_click(&e, &ev);
      key = -1;
    }
    if (key == KEY_MOUSE || key == KEY_SPELL_MENU) {
      bool correction = key == KEY_SPELL_MENU || ev.mouse_button == 2;
      if (correction && (e.spell.choosing || e.spell.n_choices)) spell_cancel(&e);
      pane_rect rects[PANE_MAX];
      pane_rects(&e, rects);
      int pane_i = pane_at(&e, ev.mouse_row, ev.mouse_col, rects);
      bool body = pane_i >= 0 && ev.mouse_row - rects[pane_i].row < pane_body_rows(&e, pane_i);
      if (correction && prompt_footer_cursor(&e) && !e.find_prompt) body = false;
      if (body || (key == KEY_MOUSE && e.comment_prompt &&
                   ev.mouse_row >= e.rows - 2 && ev.mouse_row < e.rows)) {
        e.prefix = 0;
        e.quit_confirm = false;
        mouse_click(&e, &ev);
        if (correction) {
          if (key == KEY_SPELL_MENU) e.spell.request = ev.spell_request;
          cmd_spell_correct_word(&e, key == KEY_SPELL_MENU ? KEY_SPELL_MENU : 0);
          if (key == KEY_SPELL_MENU && !e.spell.choosing && !e.spell.n_choices) spell_native_menu(&e);
        } else if (e.spell.choosing && !e.spell.native && e.active_pane == e.spell.preview_pane) {
          size_t line, col;
          pos_line_col(active_buffer(&e), active_pane(&e)->cursor, &line, &col);
          if (line >= 5 && line < (size_t)e.spell.n_choices + 5) {
            e.spell.choice = (int)line - 5;
            spell_show_choices(&e);
          }
        }
      } else if (key == KEY_SPELL_MENU) {
        e.spell.word[0] = 0;
        e.spell.request = ev.spell_request;
        spell_native_menu(&e);
      }
      action = "mouse";
      key = -1;
    }
    if (! e.debug_recording && ! e.debug_note_prompt && e.prefix == KEY_ESC && key >= 0 &&
        key != KEY_CTRL('g')) {
      e.prefix = 0;
      if (key >= 0 && key < 128) {
        key = KEY_META(key);
        action = "esc-meta";
      }
    }
    if (! e.debug_recording && e.prefix == 0) {
      int repeat = meta_repeat_key(&e, &ev, key);
      if (repeat != key) {
        key = repeat;
        action = "meta-repeat";
      }
    }

    if (e.debug_note_prompt) action = debug_note_key(&e, &ev);
    else if (e.debug_recording && key == KEY_ESC) {
      debug_stop_prompt(&e);
      action = "debug-stop";
    } else if (! e.debug_recording && key == KEY_ESC) {
      if ((e.spell.choosing && !e.spell.native) || e.command_prompt || active_buffer(&e)->kind == BUFFER_HELP) {
        dispatch(&e, key);
        action = "help-cancel";
      } else {
        e.prefix = KEY_ESC;
        set_status(&e, "Esc");
        action = "esc-prefix";
      }
    } else if (key == KEY_META('r')) {
      if (e.debug_log == NULL && debug_start(&e, path ? path : "*scratch*") == 0) {
        debug_log_key(&e, &ev, "before");
        debug_log_state(&e, "before");
        action = "debug-start";
      } else action = "debug-already-recording";
    } else if (key == KEY_PASTE_START && e.spell.choosing && !e.spell.native) {
      output ignored = read_paste(&e);
      free(ignored.data);
    } else if (key == KEY_PASTE_START && (e.switch_default >= 0 || e.find_prompt || e.search_prompt ||
               e.replace_phase || e.command_prompt || e.run_prompt || e.input_prompt ||
               e.comment_prompt || (active_buffer(&e)->kind == BUFFER_REVIEW &&
               review_comment_at(active_buffer(&e), active_pane(&e)->cursor, &(size_t){0}) >= 0))) {
      dispatch(&e, key);
      action = "prompt-paste";
    } else if (key == KEY_PASTE_START) {
      cmd_paste(&e);
      action = "paste";
    } else if (fallback_context(&e, key) && input_wait(&e, 0, false)) {
      fast_insert(&e, key);
      action = "fast-insert";
    } else if (key != KEY_ESC && key != -1) {
      if (arrow_key(key) && !e.debug_recording && !e.prefix &&
          !e.find_prompt && !active_prompt_slot(&e, &(prompt_slot){0}) && !e.replace_phase && !e.spell.choosing) {
        last_wheel = ev.wheel ? key : 0;
        wheel_started = monotonic_ms();
        long long budget = WHEEL_FRAME_MS - (ev.wheel ? frame_ms : 0);
        stalled = dispatch_arrows(&e, ev, wheel_started + budget);
      } else dispatch(&e, key);
      if (strcmp(action, "esc-meta") != 0 && strcmp(action, "meta-repeat") != 0)
        action = "dispatch";
    }
    if (e.debug_recording || e.prefix)
      e.meta_repeat_key = 0;
    else remember_meta_repeat(&e, key, ev.end_ms);

    if (e.debug_log != NULL) {
      fprintf(e.debug_log, "action=%s\n", action);
      debug_log_state(&e, "after");
      fflush(e.debug_log);
    }
  }

  run_poll(&e, true);
  int snapshot = !e.quit && session_enabled() ? session_save(&e) : 0;
  raw_off(&e);
  if (snapshot) fprintf(stderr, "edit: session snapshot failed\n");
  const char * clear = "\x1b[?1006l\x1b[?1002l\x1b[?1007l\x1b[?2004l"
    "\x1b[?25h\x1b[0 q\x1b[0m\x1b[?1049l";
  terminal_write(clear, strlen(clear));
  free(e.input.data);
  kill_ring_free(&e);
  if (e.debug_log != NULL) {
    fprintf(e.debug_log, "end_debug aborted\n");
    fclose(e.debug_log);
  }
  buffers_free(&e);
  return snapshot ? 1 : 0;
}

static int cli_print(const char * range, const char * path) {
  buffer b = {0};
  if (buffer_load_raw(&b, path) != 0) return fprintf(stderr, "edit: open failed\n"), 1;
  size_t start;
  size_t end;
  if (parse_range(range, &start, &end, &b) != 0) {
    buffer_free(&b);
    return fprintf(stderr, "edit: bad range\n"), 1;
  }
  for (size_t i = start; i < end; i++) {
    char c = buffer_at(&b, i);
    fwrite(&c, 1, 1, stdout);
  }
  buffer_free(&b);
  return 0;
}

static int cli_search(const char * point, const char * regex, const char * path) {
  buffer b = {0};
  if (buffer_load_raw(&b, path) != 0) return fprintf(stderr, "edit: open failed\n"), 1;
  size_t from;
  size_t start = 0;
  size_t end = 0;
  if (parse_point(point, &from, &b) != 0) {
    buffer_free(&b);
    return fprintf(stderr, "edit: bad point\n"), 1;
  }

  int rc = buffer_search(&b, from, regex, &start, &end);
  if (rc != 1) {
    buffer_free(&b);
    return fprintf(stderr, "edit: %s\n",
      (rc == 0) ? "no match" : "search failed"), 1;
  }

  size_t sl;
  size_t sc;
  size_t el;
  size_t ec;
  pos_line_col(&b, start, &sl, &sc);
  pos_line_col(&b, end, &el, &ec);
  printf("%zu:%zu..%zu:%zu\n", sl, sc, el, ec);
  buffer_free(&b);
  return 0;
}

static int cli_change(const char * op, const char * point_or_range,
                      const char * text, const char * path) {
  buffer b = {0};
  if (buffer_load_raw(&b, path) != 0) return fprintf(stderr, "edit: open failed\n"), 1;

  size_t n = 0;
  char * input = NULL;
  if (text != NULL) {
    if (strcmp(text, "-") == 0) input = read_stdin(&n);
    else {
      input = (char *) text;
      n = strlen(text);
    }
    if (input == NULL) {
      buffer_free(&b);
      return fprintf(stderr, "edit: input failed\n"), 1;
    }
  }

  int rc = 0;
  if (strcmp(op, "--insert") == 0) {
    size_t pos;
    rc = parse_point(point_or_range, &pos, &b) || buffer_insert(&b, pos, input, n);
  } else {
    size_t start;
    size_t end;
    rc = parse_range(point_or_range, &start, &end, &b);
    if (rc == 0) buffer_delete(&b, start, end);
    if ((rc == 0) && (strcmp(op, "--replace") == 0))
      rc = buffer_insert(&b, start, input, n);
  }

  if ((text != NULL) && (strcmp(text, "-") == 0)) free(input);
  if (rc != 0 || buffer_save(&b) != 0) {
    buffer_free(&b);
    return fprintf(stderr, "edit: change failed\n"), 1;
  }

  printf("%s\n", op + 2);
  buffer_free(&b);
  return 0;
}

static void usage(void) {
  fprintf(stderr,
    "usage:\n"
    "  edit [file|directory]\n"
    "  edit --print range file\n"
    "  edit --insert line:col text file\n"
    "  edit --delete range file\n"
    "  edit --replace range text file\n"
    "  edit --search line:col regex file\n"
    "  edit --render rows:cols file\n"
    "  edit --render-at rows:cols line:col file\n"
    "  edit --render-keys rows:cols keys file\n"
    "  edit --render-keys-color rows:cols keys file\n"
    "  edit --render-color rows:cols file\n");
}

int main(int argc, char ** argv) {
  if (argc == 1) return tui(NULL);
  if (argc == 2) return tui(argv[1]);
  if (argc == 4 && strcmp(argv[1], "--render") == 0)
    return cli_render(argv[2], argv[3]);
  if (argc == 4 && strcmp(argv[1], "--render-color") == 0)
    return cli_render_color(argv[2], argv[3]);
  if (argc == 5 && strcmp(argv[1], "--render-at") == 0)
    return cli_render_at(argv[2], argv[3], argv[4]);
  if (argc == 5 && strcmp(argv[1], "--render-keys") == 0)
    return cli_render_keys(argv[2], argv[3], argv[4]);
  if (argc == 5 && strcmp(argv[1], "--render-keys-color") == 0)
    return cli_render_keys_color(argv[2], argv[3], argv[4]);
  if (argc == 4 && strcmp(argv[1], "--print") == 0)
    return cli_print(argv[2], argv[3]);
  if (argc == 5 && strcmp(argv[1], "--search") == 0)
    return cli_search(argv[2], argv[3], argv[4]);
  if (argc == 4 && strcmp(argv[1], "--delete") == 0)
    return cli_change(argv[1], argv[2], NULL, argv[3]);
  if (argc == 5 && strcmp(argv[1], "--insert") == 0)
    return cli_change(argv[1], argv[2], argv[3], argv[4]);
  if (argc == 5 && strcmp(argv[1], "--replace") == 0)
    return cli_change(argv[1], argv[2], argv[3], argv[4]);
  usage();
  return 2;
}
