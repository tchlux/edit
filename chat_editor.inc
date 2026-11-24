// Edit-side chat operations. Included inside edit.c to use its normal edit and pane paths.
buffer *chat_document(edit_state *e, int id) { return &e->buffers[id]; }
void *chat_handle(buffer *b) { return b->chat; }
size_t chat_draft(buffer *b) { return b->chat_start; }
const char *chat_help(void) { return HELP_TEXT; }

char *chat_slice(buffer *b, size_t start, size_t *len) {
  if (start > buffer_len(b)) return NULL;
  if (*len > buffer_len(b) - start) *len = buffer_len(b) - start;
  char *text = malloc(*len + 1);
  if (!text) return NULL;
  for (size_t i = 0; i < *len; i++) text[i] = buffer_at(b, start + i);
  text[*len] = 0;
  return text;
}

void chat_status(edit_state *e, buffer *b, const char *message) {
  if (active_buffer(e) == b && !status_busy(e)) set_status(e, "%s", message);
}

size_t chat_point(edit_state *e, buffer *b, size_t pos) {
  pane *p = active_pane(e);
  if (active_buffer(e) != b) return SIZE_MAX;
  if (pos != SIZE_MAX) {
    p->cursor = pos;
    p->preferred_col = SIZE_MAX;
    clear_mark(e);
  }
  return p->cursor;
}

buffer *chat_target(edit_state *e, bool fresh, int target) {
  buffer *b = active_buffer(e);
  if (!fresh && b->chat) return b;
  int id = -1;
  if (!fresh) {
    for (int i = 0; i < e->n_panes; i++)
      if (pane_buffer(e, &e->panes[i])->chat) {
        e->active_pane = i;
        return active_buffer(e);
      }
    for (int i = e->n_buffers - 1; i >= 0; i--)
      if (e->buffers[i].chat) {
        id = i;
        break;
      }
  }
  bool split = !b->chat && target < 0;
  if (id < 0 && !reserve_buffer_slot(e, e->n_buffers)) {
    set_status(e, "cannot allocate chat buffer");
    return NULL;
  }
  if (split) {
    int count = e->n_panes;
    split_pane(e, LAYOUT_COLS);
    if (e->n_panes == count) return NULL;
    e->active_pane++;
  }
  if (id < 0) {
    char path[PATH_SIZE];
    id = e->n_buffers;
    buffer *new = &e->buffers[id];
    char name[48];
    struct stat st;
    for (unsigned n = 1;; n++) {
      snprintf(name, sizeof(name), "chat-%u.editchat", n);
      if (path_absolute(name, path, sizeof(path))) {
        path[0] = 0;
        break;
      }
      if (path_buffer(e, path) < 0 && lstat(path, &st)) {
        if (errno != ENOENT) path[0] = 0;
        break;
      }
    }
    if (!*path || buffer_blank(new, path) || !(new->chat = chat_open(NULL, 0))) {
      buffer_free(new);
      if (split) cmd_close_pane(e, 0);
      set_status(e, "cannot initialize chat from ~/.agents.md");
      return NULL;
    }
    e->n_buffers++;
    chat_restore(new);
    new->dirty = true;
    new->spelling_off = true;
    new->cursor = buffer_len(new);
  }
  if (target >= 0) {
    save_pane_state(e);
    e->active_pane = target;
  }
  leave_pane_buffer(e);
  b = &e->buffers[id];
  *active_pane(e) =
      (pane){.buffer = id, .cursor = b->cursor, .top = b->top, .wrap = 2, .preferred_col = SIZE_MAX};
  refresh_buffer_list(e);
  return b;
}

// Replace only the changed transcript suffix, retaining the draft and scroll position.
void chat_replace_view(edit_state *e, buffer *b, size_t start, const char *text, size_t len,
                       bool keep_draft) {
  size_t old = keep_draft ? b->chat_start : buffer_len(b);
  size_t end = start + len;
  while (start < old && len && buffer_at(b, start) == *text) {
    start++;
    text++;
    len--;
  }
  if (start == old && !len) {
    b->chat_start = end;
    return;
  }
  if (start < old) buffer_delete(b, start, old);
  if (len) buffer_insert(b, start, text, len);
  b->chat_start = end;
  history_free_buffer(b);
  b->clean_at = -1;
  if (!e) return;
  for (int i = 0; i < e->n_panes; i++) {
    pane *p = &e->panes[i];
    if (pane_buffer(e, p) != b) continue;
    if (p->cursor >= old)
      p->cursor = end + (p->cursor - old);
    else if (p->cursor > start)
      p->cursor = start;
    if (p->top > p->cursor) p->top = p->cursor;
    if (p->mark_active && p->mark > start) p->mark_active = false;
  }
}

bool chat_info(edit_state *e, int i, chat_buffer_info *info, buffer **document) {
  if (i < 0 || i >= e->n_buffers) return false;
  buffer *b = *document = &e->buffers[i];
  *info = (chat_buffer_info){.name = b->path,
                             .length = buffer_len(b),
                             .point = b->cursor,
                             .writable = !b->chat && !read_only_buffer(b) &&
                                         (b->kind == BUFFER_FILE || b->kind == BUFFER_SCRATCH),
                             .revision = b->revision, .review_version = b->review_version,
                             .suggested = b->suggested, .dirty = b->dirty};
  for (int j = 0; j < e->n_panes; j++) {
    pane *p = &e->panes[j];
    if (p->buffer != i) continue;
    int k = info->panes++;
    info->views[k].pane = j + 1;
    info->views[k].point = p->cursor;
    info->views[k].mark = p->mark_active ? p->mark : SIZE_MAX;
    info->views[k].focused = j == e->active_pane;
    if (!k || j == e->active_pane) info->point = p->cursor;
  }
  pos_line_col(b, info->point, &info->line, &info->column);
  return true;
}

const char *chat_create(edit_state *e, const char *name, const char *text, size_t len) {
  char path[PATH_SIZE];
  struct stat st;
  if (!*name || path_absolute(name, path, sizeof(path))) return "Use a new filename.";
  char local[PATH_SIZE];
  if (path_absolute(file_name(name), local, sizeof(local)) || strcmp(local, path))
    return "Use a new filename in the editor's working directory.";
  if (!lstat(path, &st) || errno != ENOENT || path_buffer(e, path) >= 0) return "Name already exists.";
  if (!reserve_buffer_slot(e, e->n_buffers)) return "Cannot allocate buffer.";
  buffer *b = &e->buffers[e->n_buffers];
  if (buffer_blank(b, path)) return "Allocation failed.";
  e->n_buffers++;
  const char *result = chat_edit(e, b, 0, 0, text, len);
  if (strcmp(result, "Applied in Edit.")) {
    e->n_buffers--;
    buffer_free(b);
    return result;
  }
  b->dirty = true;
  refresh_buffer_list(e);
  return "Created in Edit.";
}

const char *chat_edit(edit_state *e, buffer *b, size_t pos, size_t remove, const char *text, size_t len) {
  if (b->chat || read_only_buffer(b) || (b->kind != BUFFER_FILE && b->kind != BUFFER_SCRATCH))
    return "Buffer is read only.";
  if (pos > buffer_len(b) || remove > buffer_len(b) - pos) return "Range changed.";
  int active = e->active_pane, id = (int)(b - e->buffers);
  pane saved = *active_pane(e);
  int shown = -1;
  for (int i = 0; i < e->n_panes; i++)
    if (e->panes[i].buffer == id) {
      shown = i;
      break;
    }
  if (shown >= 0)
    e->active_pane = shown;
  else
    *active_pane(e) = (pane){.buffer = id, .cursor = b->cursor};
  pane *p = active_pane(e);
  unsigned group = ++b->history_group;
  int rc = edit_delete(e, pos, pos + remove, group, true);
  if (!rc) rc = edit_insert(e, pos, text, len, group, true);
  if (!rc && p->cursor >= pos)
    p->cursor = pos + len + (p->cursor > pos + remove ? p->cursor - pos - remove : 0);
  if (shown < 0) {
    b->cursor = p->cursor;
    *p = saved;
  }
  e->active_pane = active;
  return rc ? "Edit failed." : "Applied in Edit.";
}

// A partial first line can host a comment when only its indentation precedes the selection.
size_t chat_line_anchor(buffer *source, size_t pos, bool *crlf) {
  size_t start = line_start(source, pos);
  for (size_t i = start; i < pos; i++)
    if (buffer_at(source, i) != ' ' && buffer_at(source, i) != '\t') return SIZE_MAX;
  syntax_point state = syntax_before(source, start);
  if (state.quote || state.block || state.fence) return SIZE_MAX;
  size_t end = line_end(source, pos);
  *crlf = end < buffer_len(source) ? end && buffer_at(source, end - 1) == '\r'
                                   : start >= 2 && buffer_at(source, start - 2) == '\r';
  size_t prev = start ? start - 1 : 0;
  if (prev && buffer_at(source, prev - 1) == '\r') prev--;
  if (prev && buffer_at(source, prev - 1) == '\\') return SIZE_MAX;
  return start;
}

// Reserve the gap and undo records before inserting the validated batch, last anchor first.
bool chat_propose(edit_state *e, buffer *source, const chat_insertion *items, int count) {
  if (!source->suggested || read_only_buffer(source)) return false;
  if (!count) return true;
  size_t total = 0;
  for (int i = 0; i < count; i++) total += items[i].len;
  if (buffer_gap(source, total)) return false;
  int old = source->n_history;
  unsigned group = ++source->history_group;
  for (int i = count - 1; i >= 0; i--) {
    if (history_add(source, HIST_INSERT, items[i].pos, items[i].text, items[i].len, group)) {
      while (source->n_history > old) history_free_one(&source->history[--source->n_history]);
      return false;
    }
  }
  // Replace any redo tail with the already allocated records.
  source->n_history = old;
  history_truncate(source);
  memmove(source->history + source->undo_at, source->history + old, count * sizeof(history));
  source->n_history = source->undo_at + count;
  pane *p = active_pane(e);
  pane saved = *p;
  p->buffer = (int)(source - e->buffers);
  for (int i = count - 1; i >= 0; i--) {
    edit_insert_raw(e, items[i].pos, items[i].text, items[i].len);
    if (saved.buffer == p->buffer && p->cursor >= items[i].pos) p->cursor += items[i].len;
  }
  if (saved.buffer != p->buffer) *p = saved;
  source->undo_at = source->redo_end = source->n_history;
  buffer_refresh_dirty(source);
  track_rebuild(source);
  return true;
}

buffer *chat_active(edit_state *e, bool writing) {
  buffer *b = active_buffer(e);
  if (b->chat) {
    if (writing && b->read_only) {
      set_status(e, "read only");
      return NULL;
    }
    return b;
  }
  set_status(e, "select a chat buffer first");
  return NULL;
}
#include "chat-annotate.inc"

static int cmd_chat_annotate(edit_state *e, int key) {
  (void)key;
  pane *p = active_pane(e);
  buffer *source = active_buffer(e);
  if (source->chat || read_only_buffer(source) ||
      (source->kind != BUFFER_FILE && source->kind != BUFFER_SCRATCH))
    return set_status(e, "select an editable source buffer"), 0;

  size_t point = p->cursor, start = SIZE_MAX, end = 0, line, column;
  bool selected = region_range(p, &start, &end);
  pos_line_col(source, point, &line, &column);
  int source_id = p->buffer, source_pane = e->active_pane;
  bool already_tracking = source->suggested, was_visible = source->comments_visible;
  if (!already_tracking) cmd_suggested(e, 0);
  if (!source->suggested) return 0;
  int target = largest_other_pane(e);
  for (int i = 0; i < e->n_panes; i++)
    if (pane_buffer(e, &e->panes[i])->kind == BUFFER_REVIEW) target = i;
  buffer *chat = chat_target(e, true, target);
  source = &e->buffers[source_id];
  if (!chat) {
    e->active_pane = source_pane;
    if (!already_tracking) review_clear(source);
    source->comments_visible = was_visible;
    e->review_expand_pending = false;
    return 0;
  }
  source->comments_visible = false;
  e->review_expand_pending = false;
  if (prepare_review(e, review_buffer(e), source_id) < 0) return set_status(e, "cannot allocate review buffer"), 0;
  chat = active_buffer(e);
  source = &e->buffers[source_id];
  refresh_buffer_list(e);

  chat_buffer_info info;
  buffer *doc;
  chat_info(e, source_id, &info, &doc);
  chat_bind_annotation(chat, &info, start, end, point);
  output prompt = {0};
  out_f(&prompt, "%s\n\n%s\nBuffer: %s\nCursor: byte %zu (line %zu, column %zu)\nScope: ",
        chat_annotate_prompt, selected ? chat_annotate_selection : chat_annotate_function,
        source->path, point, line, column);
  if (selected) {
    out_f(&prompt, "selected bytes [%zu, %zu), end exclusive. Exact selection follows:\n", start, end);
    size_t len = end - start;
    char *text = chat_slice(source, start, &len);
    size_t expected = prompt.len + len;
    if (text) out_add(&prompt, text, len);
    free(text);
    if (prompt.len != expected) { free(prompt.data); return set_status(e, "cannot read selection"), 0; }
  } else out_s(&prompt, "innermost function containing the cursor");
  int rc = !prompt.data || buffer_insert(chat, buffer_len(chat), prompt.data, prompt.len);
  free(prompt.data);
  if (rc) return set_status(e, "cannot insert annotation prompt"), 0;
  return chat_command(e, CHAT_SEND);
}
static int chat_decode(buffer *b) {
  size_t head = strlen(CHAT_MAGIC), len = buffer_len(b);
  if (len < head) return 0;
  for (size_t i = 0; i < head; i++)
    if (buffer_at(b, i) != CHAT_MAGIC[i]) return 0;
  len -= head;
  char *archive = chat_slice(b, head, &len);
  if (!archive) return -1;
  b->chat = chat_open(archive, len);
  free(archive);
  if (!b->chat) return -1;
  chat_restore(b);
  size_t n = 0;
  char *draft = chat_saved_draft(b->chat, &n);
  if (!draft) return -1;
  int rc = n ? buffer_insert(b, buffer_len(b), draft, n) : 0;
  free(draft);
  b->cursor = buffer_len(b);
  b->spelling_off = true;
  b->clean_at = 0;
  b->dirty = false;
  return rc;
}

static int chat_save_as_cmd(edit_state *e, int key) {
  (void)key;
  if (!chat_active(e, false)) return 0;
  e->find_prompt = e->chat_save_as = true;
  e->footer[0] = 0;
  set_status(e, "save chat as: ");
  e->find_path[0] = 0;
  e->find_len = e->find_pos = 0;
  e->find_origin_pane = e->active_pane;
  e->prompt_overflow = NULL;
  clear_prompt_mark(e);
  return 0;
}
static int chat_save_path(edit_state *e) {
  buffer *b = active_buffer(e);
  char path[PATH_SIZE];
  struct stat st;
  if (!b->chat || !e->find_len || path_absolute(e->find_path, path, sizeof(path)))
    return set_footer(e, "enter a file path"), 0;
  if (strcmp(path, b->path) && (path_buffer(e, path) >= 0 || !lstat(path, &st) || errno != ENOENT))
    return set_footer(e, "choose a new file path"), 0;
  char *old = b->path;
  time_t mtime = b->disk_mtime;
  if (strcmp(path, old)) b->disk_mtime = 0;
  b->path = _dup(path);
  if (!b->path || buffer_save_source(b)) {
    free(b->path);
    b->path = old;
    b->disk_mtime = mtime;
    return set_footer(e, "save failed"), 0;
  }
  free(old);
  e->chat_save_as = e->find_prompt = false;
  e->footer[0] = 0;
  clear_prompt_mark(e);
  recent_save(b->path);
  refresh_buffer_list(e);
  return set_status(e, "saved %s", b->path), 0;
}
