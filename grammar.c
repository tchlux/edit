// ___________________________________________________________________
//                            grammar.c
//
// DESCRIPTION
//  Small native syntax grammar loader for edit. It keeps grammars as
//  plain line-oriented text and uses regex.c for matching.
//
// COMPILATION
//  cc -std=c11 -Wall -Wextra -pedantic -c grammar.c
// ___________________________________________________________________

#include "grammar.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void matchan(const char * regex, const char * string, size_t len,
             int * n, int ** starts, int ** ends);

static char * _space(char * s) {
  while ((*s != '\0') && (! isspace((unsigned char) *s))) s++;
  if (*s == '\0') return s;
  *s++ = '\0';
  while (isspace((unsigned char) *s)) s++;
  return s;
}

static char * _trim(char * s) {
  while (isspace((unsigned char) *s)) s++;
  for (size_t n = strlen(s); (n > 0) && isspace((unsigned char) s[n-1]); n--)
    s[n-1] = '\0';
  return s;
}

static const char * _sgr(grammar * g, const char * scope) {
  for (int i = 0; i < g->n_styles; i++)
    if (strcmp(g->styles[i].scope, scope) == 0)
      return g->styles[i].sgr;
  return "0";
}

static int _style(grammar * g, const char * scope, const char * sgr) {
  if (g->n_styles >= GRAMMAR_MAX_STYLES || strlen(scope) >= GRAMMAR_SCOPE_SIZE ||
      strlen(sgr) >= GRAMMAR_SGR_SIZE) return -1;
  strcpy(g->styles[g->n_styles].scope, scope);
  strcpy(g->styles[g->n_styles].sgr, sgr);
  g->n_styles++;
  return 0;
}

static int _rule(grammar * g, const char * scope, const char * value, int word) {
  if (g->n_rules >= GRAMMAR_MAX_RULES || strlen(scope) >= GRAMMAR_SCOPE_SIZE ||
      strlen(value) >= GRAMMAR_REGEX_SIZE) return -1;
  strcpy(g->rules[g->n_rules].scope, scope);
  strcpy(g->rules[g->n_rules].regex, value);
  g->rules[g->n_rules].word = word;
  g->n_rules++;
  return 0;
}

static int _parse(grammar * g, char * line) {
  char * kind = _trim(line);
  if ((*kind == '\0') || (*kind == '#')) return 0;
  char * scope = _space(kind);
  char * value = _space(scope);

  if (strcmp(kind, "style") == 0) return _style(g, scope, value);
  else if (strcmp(kind, "rule") == 0) return _rule(g, scope, value, 0);
  else if (strcmp(kind, "word") == 0) {
    while (*value != '\0') {
      char * next = _space(value);
      if (_rule(g, scope, value, 1) != 0) return -1;
      value = next;
    }
  }
  return 0;
}

void grammar_load_default(grammar * g) {
  memset(g, 0, sizeof(*g));
  g->is_default = 1;
  _style(g, "comment", "38;2;255;127;36");
  _style(g, "string", "38;2;255;160;122");
  _style(g, "stringtag", "38;2;127;255;212");
  _style(g, "number", "38;2;176;196;222");
  _style(g, "keyword", "38;2;0;255;255");
  _style(g, "type", "38;2;152;251;152");
  _style(g, "class", "38;2;152;251;152");
  _style(g, "function", "38;2;135;206;250");
  _style(g, "call", "38;2;224;224;224");
  _style(g, "builtin", "38;2;176;196;222");
  _style(g, "constant", "38;2;127;255;212");
  _style(g, "preproc", "38;2;238;221;130");
  _style(g, "preprocarg", "38;2;176;196;222");
  _style(g, "decorator", "38;2;221;160;221");
  _style(g, "variable", "38;2;238;221;130");
  _style(g, "assign", "38;2;238;221;130");
  _style(g, "operator", "38;2;224;224;224");
}

int grammar_load(grammar * g, const char * path) {
  memset(g, 0, sizeof(*g));
  FILE * f = fopen(path, "r");
  if (f == NULL) return -1;

  char * line = NULL;
  size_t cap = 0;
  int rc = 0;
  while (getline(&line, &cap, f) >= 0) {
    if (_parse(g, line) != 0) {
      rc = -1;
      break;
    }
  }
  if (ferror(f)) rc = -1;
  free(line);
  fclose(f);
  if (rc != 0) memset(g, 0, sizeof(*g));
  return rc;
}

static int _boundary(char c) {
  return ! (isalnum((unsigned char) c) || c == '_');
}

static int _suffix(const char * path, const char * suffix) {
  if (path == NULL) return 0;
  size_t n = strlen(path);
  size_t m = strlen(suffix);
  if (m > n) return 0;
  for (size_t i = 0; i < m; i++)
    if (tolower((unsigned char) path[n - m + i]) !=
        tolower((unsigned char) suffix[i]))
      return 0;
  return 1;
}

static int _markdown_path(const char * path) {
  return (path && !strcmp(path, "*run*")) || _suffix(path, ".md") ||
    _suffix(path, ".markdown") || _suffix(path, ".txt");
}

static int _fortran_path(const char * path) {
  return _suffix(path, ".f90") || _suffix(path, ".f95") || _suffix(path, ".f03") || _suffix(path, ".f08");
}

static void _paint(const char ** sgrs, size_t len, size_t start, size_t end,
                   const char * sgr) {
  if (start > len) start = len;
  if (end > len) end = len;
  for (size_t i = start; i < end; i++)
    if (sgrs[i] == NULL) sgrs[i] = sgr;
}

static void _paint_over(const char ** sgrs, size_t len, size_t start, size_t end,
                        const char * sgr) {
  if (start > len) start = len;
  if (end > len) end = len;
  for (size_t i = start; i < end; i++) sgrs[i] = sgr;
}

static void _clear(const char ** sgrs, size_t len, size_t start, size_t end) {
  if (start > len) start = len;
  if (end > len) end = len;
  for (size_t i = start; i < end; i++) sgrs[i] = NULL;
}

static void _attr(int * attrs, size_t len, size_t start, size_t end, int attr) {
  if (start > len) start = len;
  if (end > len) end = len;
  for (size_t i = start; i < end; i++) attrs[i] |= attr;
}

// Mark prose without tying its meaning to a theme's colors.
static void _spell(int * attrs, size_t start, size_t end, int enabled) {
  for (size_t i = start; attrs && i < end; i++) {
    if (enabled) attrs[i] |= GRAMMAR_ATTR_SPELL;
    else attrs[i] &= ~GRAMMAR_ATTR_SPELL;
  }
}

static int _word_start(char c) {
  return isalpha((unsigned char) c) || c == '_';
}

static int _word_char(char c) {
  return isalnum((unsigned char) c) || c == '_';
}

static int _word_in(const char * words, const char * s, size_t n) {
  const char * p = words;
  while (*p != '\0') {
    while (*p == ' ') p++;
    const char * q = p;
    while (*q != '\0' && *q != ' ') q++;
    if ((size_t) (q - p) == n && memcmp(p, s, n) == 0) return 1;
    p = q;
  }
  return 0;
}

static int _word_in_ci(const char * words, const char * s, size_t n) {
  const char * p = words;
  while (*p != '\0') {
    while (*p == ' ') p++;
    const char * q = p;
    while (*q != '\0' && *q != ' ') q++;
    if ((size_t) (q - p) == n) {
      size_t i = 0;
      while (i < n && tolower((unsigned char) p[i]) ==
             tolower((unsigned char) s[i])) i++;
      if (i == n) return 1;
    }
    p = q;
  }
  return 0;
}

static size_t _quote_end(const char * line, size_t len, size_t i) {
  char quote = line[i++];
  while (i < len) {
    if (line[i] == '\\' && i + 1 < len) i += 2;
    else if (line[i++] == quote) break;
  }
  return i;
}

static size_t _fortran_quote_end(const char * line, size_t len, size_t i) {
  char quote = line[i++];
  while (i < len) {
    if (line[i] == quote && i + 1 < len && line[i+1] == quote) i += 2;
    else if (line[i++] == quote) break;
  }
  return i;
}

static size_t _string_prefix(const char * line, size_t i, int * fstring) {
  size_t s = i;
  *fstring = 0;
  while (s > 0 && i - s < 2 && strchr("fFrRbBuU", line[s-1]) != NULL) s--;
  if (s > 0 && _word_char(line[s-1])) s = i;
  for (size_t j = s; j < i; j++)
    if (line[j] == 'f' || line[j] == 'F') *fstring = 1;
  return s;
}

static int _triple_at(const char * line, size_t len, size_t i, char quote) {
  return i + 2 < len && line[i] == quote && line[i+1] == quote && line[i+2] == quote;
}

static size_t _triple_end(const char * line, size_t len, size_t i, char quote) {
  for (i += 3; i + 2 < len; i++)
    if (_triple_at(line, len, i, quote)) return i + 3;
  return len;
}

static size_t _triple_close(const char * line, size_t len, char quote) {
  for (size_t i = 0; i + 2 < len; i++)
    if (_triple_at(line, len, i, quote)) return i + 3;
  return len;
}

static size_t _number_end(const char * line, size_t len, size_t i) {
  if (i + 2 < len && line[i] == '0' && (line[i+1] == 'x' || line[i+1] == 'X')) {
    i += 2;
    while (i < len && isxdigit((unsigned char) line[i])) i++;
    return i;
  }
  while (i < len && isdigit((unsigned char) line[i])) i++;
  if (i + 1 < len && line[i] == '.' && isdigit((unsigned char) line[i+1]))
    while (++i < len && isdigit((unsigned char) line[i])) {}
  return i;
}

static size_t _fortran_number_end(const char * line, size_t len, size_t i) {
  while (i < len && isdigit((unsigned char) line[i])) i++;
  if (i + 1 < len && line[i] == '.' && isdigit((unsigned char) line[i+1]))
    while (++i < len && isdigit((unsigned char) line[i])) {}
  if (i < len && (line[i] == 'e' || line[i] == 'E')) {
    size_t j = i + 1;
    if (j < len && (line[j] == '+' || line[j] == '-')) j++;
    if (j < len && isdigit((unsigned char) line[j])) {
      while (++j < len && isdigit((unsigned char) line[j])) {}
      i = j;
    }
  }
  if (i < len && line[i] == '_') {
    i++;
    while (i < len && _word_char(line[i])) i++;
  }
  return i;
}

static int _fortran_after(const char * line, size_t start, const char * words) {
  size_t i = start;
  while (i > 0 && isspace((unsigned char) line[i-1])) i--;
  size_t end = i;
  while (i > 0 && _word_char(line[i-1])) i--;
  return _word_in_ci(words, line + i, end - i);
}

static size_t _fortran_dot_end(const char * line, size_t len, size_t i) {
  size_t j = i + 1;
  while (j < len && isalpha((unsigned char) line[j])) j++;
  if (j < len && line[j] == '.') j++;
  if (j < len && line[j] == '_') {
    j++;
    while (j < len && _word_char(line[j])) j++;
  }
  return j;
}

static int _call_ahead(const char * line, size_t len, size_t i) {
  while (i < len && isspace((unsigned char) line[i])) i++;
  return i < len && line[i] == '(';
}

static int _after_class(const char * line, size_t start) {
  size_t i = start;
  while (i > 0 && isspace((unsigned char) line[i-1])) i--;
  size_t end = i;
  while (i > 0 && _word_char(line[i-1])) i--;
  return end - i == 5 && memcmp(line + i, "class", 5) == 0;
}

static int _after_def(const char * line, size_t start) {
  size_t i = start;
  while (i > 0 && isspace((unsigned char) line[i-1])) i--;
  size_t end = i;
  while (i > 0 && _word_char(line[i-1])) i--;
  return end - i == 3 && memcmp(line + i, "def", 3) == 0;
}

static int _def_params(const char * line, size_t start) {
  int seen_def = 0;
  int depth = 0;
  for (size_t i = 0; i < start;) {
    if (_word_start(line[i])) {
      size_t j = i + 1;
      while (j < start && _word_char(line[j])) j++;
      if (j - i == 3 && memcmp(line + i, "def", 3) == 0) seen_def = 1;
      i = j;
    } else {
      if (seen_def && line[i] == '(') depth++;
      else if (seen_def && line[i] == ')' && depth > 0) depth--;
      i++;
    }
  }
  return seen_def && depth > 0;
}

static int _assignment_ahead(const char * line, size_t len,
                             size_t start, size_t end) {
  size_t prev = start;
  while (prev > 0 && isspace((unsigned char) line[prev-1])) prev--;
  if ((prev > 0 && (line[prev-1] == '.' || line[prev-1] == ':')) ||
      _def_params(line, start))
    return 0;
  while (end < len && isspace((unsigned char) line[end])) end++;
  if (end < len && line[end] == '=')
    return end + 1 >= len || line[end+1] != '=';
  if (end >= len || line[end] != ':') return 0;
  for (size_t i = end + 1; i < len && line[i] != ',' && line[i] != ')'; i++)
    if (line[i] == '=') return i + 1 >= len || line[i+1] != '=';
  return 0;
}

static int _preproc(const char * line, size_t len, size_t * start, size_t * end) {
  size_t i = 0;
  while (i < len && (line[i] == ' ' || line[i] == '\t')) i++;
  if (i >= len || line[i] != '#') return 0;
  size_t j = i + 1;
  while (j < len && isalpha((unsigned char) line[j])) j++;
  if (j == i + 1) return 0;
  *start = i;
  *end = j;
  return _word_in("include define if ifdef ifndef elif else endif pragma undef error",
                  line + i + 1, j - i - 1);
}

static void _command_subs(grammar * g, const char * line, size_t len,
                          size_t start, size_t end, const char ** sgrs) {
  for (size_t i = start; i + 2 < end;) {
    if (line[i] != '$' || line[i+1] != '(') {
      i++;
      continue;
    }
    size_t j = i + 2;
    while (j < end && isspace((unsigned char) line[j])) j++;
    if (j < end && _word_start(line[j])) {
      size_t k = j + 1;
      while (k < end && _word_char(line[k])) k++;
      _paint_over(sgrs, len, j, k, _sgr(g, "builtin"));
    }
    i = j + 1;
  }
}

// Emacs Python mode gives print and exec the keyword face and other builtins blue.
static const char * _python_name(grammar * g, const char * line, size_t i, size_t j) {
  size_t prev = i;
  while (prev && isspace((unsigned char)line[prev-1])) prev--;
  if (prev && line[prev-1] == '.') return NULL;
  const char * word = line + i;
  size_t n = j - i;
  if (_word_in("and as assert async await break class continue def del elif else except "
               "finally for from global if import in is lambda nonlocal not or pass raise "
               "return try while with yield print exec", word, n)) return _sgr(g, "keyword");
  if (_word_in("True False None Ellipsis NotImplemented __debug__", word, n)) return _sgr(g, "constant");
  if (_word_in("abs aiter all anext any ascii bin bool breakpoint bytearray bytes callable chr "
               "classmethod compile complex delattr dict dir divmod enumerate eval filter float "
               "format frozenset getattr globals hasattr hash help hex id input int isinstance "
               "issubclass iter len list locals map max memoryview min next object oct open ord "
               "pow property range repr reversed round set setattr slice sorted staticmethod str "
               "sum super tuple type vars zip __import__", word, n)) return _sgr(g, "builtin");
  return NULL;
}

static void _code_expr(grammar * g, const char * line, size_t len,
                       size_t start, size_t end, const char ** sgrs) {
  _clear(sgrs, len, start, end);
  for (size_t i = start; i < end;) {
    if (line[i] == '"' || line[i] == '\'') {
      size_t j = _quote_end(line, end, i);
      _paint(sgrs, len, i, j, _sgr(g, "string"));
      i = j;
    } else if (isdigit((unsigned char) line[i])) {
      size_t j = _number_end(line, end, i);
      _paint(sgrs, len, i, j, _sgr(g, "number"));
      i = j;
    } else if (_word_start(line[i])) {
      size_t j = i + 1;
      while (j < end && _word_char(line[j])) j++;
      const char * sgr = _python_name(g, line, i, j);
      if (sgr != NULL) _paint(sgrs, len, i, j, sgr);
      i = j;
    } else {
      if (strchr("-+*/%=!<>|&^~:.,;(){}[]", line[i]) != NULL)
        _paint(sgrs, len, i, i + 1, _sgr(g, "operator"));
      i++;
    }
  }
}

static void _fstring_exprs(grammar * g, const char * line, size_t len,
                           size_t start, size_t end, const char ** sgrs) {
  for (size_t i = start; i < end; i++) {
    if (line[i] == '{' && i + 1 < end && line[i+1] == '{') {
      i++;
    } else if (line[i] == '{') {
      size_t j = i + 1;
      while (j < end && line[j] != '}') j++;
      if (j >= end) return;
      _paint_over(sgrs, len, i, i + 1, _sgr(g, "operator"));
      _code_expr(g, line, len, i + 1, j, sgrs);
      _paint_over(sgrs, len, j, j + 1, _sgr(g, "operator"));
      i = j;
    }
  }
}

static size_t _lead(const char * line, size_t len) {
  size_t i = 0;
  while (i < len && isspace((unsigned char) line[i])) i++;
  return i;
}

static int _md_fence(const char * line, size_t len) {
  size_t i = 0;
  while (i < len && i < 4 && line[i] == ' ') i++;
  return i + 2 < len && (line[i] == '`' || line[i] == '~') &&
    line[i+1] == line[i] && line[i+2] == line[i];
}

static int _md_heading(const char * line, size_t len) {
  size_t i = 0;
  while (i < len && i < 4 && line[i] == ' ') i++;
  size_t j = i;
  while (j < len && j - i < 6 && line[j] == '#') j++;
  return j > i && (j == len || isspace((unsigned char) line[j]));
}

static int _md_rule(const char * line, size_t len) {
  size_t i = _lead(line, len);
  if (i >= len || strchr("-*_", line[i]) == NULL) return 0;
  char c = line[i];
  int n = 0;
  for (; i < len; i++) {
    if (line[i] == c) n++;
    else if (!isspace((unsigned char) line[i])) return 0;
  }
  return n >= 3;
}

static size_t _url_end(const char * line, size_t len, size_t i) {
  while (i < len && !isspace((unsigned char) line[i]) &&
         strchr(")]}\"'", line[i]) == NULL)
    i++;
  while (i > 0 && strchr(".,;:", line[i-1]) != NULL) i--;
  return i;
}

static void _document_urls(grammar * g, const char * line, size_t len,
                           const char ** sgrs) {
  for (size_t i = 0; i + 7 < len; i++) {
    if (memcmp(line + i, "http://", 7) == 0 ||
        memcmp(line + i, "https://", 8) == 0) {
      size_t j = _url_end(line, len, i);
      _paint(sgrs, len, i, j, _sgr(g, "function"));
      i = j;
    }
  }
}

static void _document_notes(grammar * g, const char * line, size_t len,
                            const char ** sgrs) {
  const char * words = "TODO FIXME NOTE WARN";
  for (size_t i = 0; i < len;) {
    if (!_word_start(line[i])) {
      i++;
      continue;
    }
    size_t j = i + 1;
    while (j < len && _word_char(line[j])) j++;
    if (_word_in(words, line + i, j - i))
      _paint(sgrs, len, i, j, _sgr(g, "constant"));
    i = j;
  }
}

static void _markdown_inline(grammar * g, const char * line, size_t len,
                             const char ** sgrs, int * attrs, int run) {
  for (size_t i = 0; i < len; i++) {
    if (line[i] == '`') {
      size_t j = i + 1;
      while (j < len && line[j] != '`') j++;
      if (j < len) {
        _paint(sgrs, len, i, j + 1, _sgr(g, "string"));
        i = j;
      }
    } else if (line[i] == '[') {
      size_t j = i + 1;
      while (j + 1 < len && !(line[j] == ']' && line[j+1] == '(')) j++;
      if (j + 1 < len) {
        size_t k = j + 2;
        while (k < len && line[k] != ')') k++;
        if (k < len) {
          _paint(sgrs, len, i, i + 1, _sgr(g, "operator"));
          _paint(sgrs, len, j, j + 2, _sgr(g, "operator"));
          _paint(sgrs, len, j + 2, k, _sgr(g, "function"));
          _paint(sgrs, len, k, k + 1, _sgr(g, "operator"));
          i = k;
        }
      }
    } else if (line[i] == '*' || line[i] == '_') {
      char c = line[i];
      size_t n = (i + 2 < len && line[i+1] == c && line[i+2] == c) ? 3 :
        (i + 1 < len && line[i+1] == c) ? 2 : 1;
      size_t j = i + n;
      while (j + n <= len && memcmp(line + j, line + i, n) != 0) j++;
      if (j > i + n && j + n <= len) {
        int attr = (n & 1 ? GRAMMAR_ATTR_ITALIC : 0) |
          (n >= 2 ? GRAMMAR_ATTR_BOLD : 0);
        _paint(sgrs, len, i, i + n, _sgr(g, "decorator"));
        _attr(attrs, len, i + n, j, attr);
        _paint(sgrs, len, j, j + n, _sgr(g, "decorator"));
        i = j + n - 1;
      }
    } else if (run && (line[i] == '"' || line[i] == '\'') && (!i || !_word_char(line[i-1]))) {
      size_t j = _quote_end(line, len, i);
      if (j > i + 1 && line[j-1] == line[i]) {
        _paint_over(sgrs, len, i, j, _sgr(g, "string"));
        i = j - 1;
      }
    } else if (run && isdigit((unsigned char) line[i])) {
      size_t j = _number_end(line, len, i);
      _paint(sgrs, len, i, j, _sgr(g, "number"));
      i = j - 1;
    } else if (run && _word_start(line[i])) {
      size_t j = i + 1;
      while (j < len && _word_char(line[j])) j++;
      const char * word = line + i;
      if (_word_in("true false null True False None NULL", word, j - i))
        _paint(sgrs, len, i, j, _sgr(g, "constant"));
      else if (_word_in("if else for while switch case break continue return def class "
                        "import try except catch throw raise const let var function", word, j - i))
        _paint(sgrs, len, i, j, _sgr(g, "keyword"));
      i = j - 1;
    }
  }
}

static void _document_highlight(grammar * g, const char * path, const char * line,
                                size_t len, const char ** sgrs, int * attrs) {
  int run = !strcmp(path, "*run*");
  size_t i = _lead(line, len);

  if (g->markdown_fence != '\0' || _md_fence(line, len)) {
    _paint(sgrs, len, 0, len, _sgr(g, "string"));
    return;
  }
  if (_md_heading(line, len)) {
    _paint(sgrs, len, 0, len, _sgr(g, "function"));
    return;
  }
  if (_md_rule(line, len)) {
    _paint(sgrs, len, 0, len, _sgr(g, run ? "decorator" : "operator"));
    return;
  }
  if (i < len && line[i] == '>') _paint(sgrs, len, i, i + 1, _sgr(g, "comment"));
  if (i + 1 < len && strchr("-+*", line[i]) != NULL &&
      isspace((unsigned char) line[i+1]))
    _paint(sgrs, len, i, i + 1, _sgr(g, "operator"));
  if (i + 2 < len && isdigit((unsigned char) line[i])) {
    size_t j = i;
    while (j < len && isdigit((unsigned char) line[j])) j++;
    if (j + 1 < len && line[j] == '.' && isspace((unsigned char) line[j+1]))
      _paint(sgrs, len, i, j + 1, _sgr(g, "operator"));
  }

  _document_urls(g, line, len, sgrs);
  _document_notes(g, line, len, sgrs);
  _markdown_inline(g, line, len, sgrs, attrs, run);
}

static void _fortran_highlight(grammar * g, const char * line, size_t len,
                               const char ** sgrs) {
  const char * keywords =
    "MODULE USE ONLY IMPLICIT NONE PARAMETER SAVE TARGET OPTIONAL PUBLIC PRIVATE "
    "CONTAINS FUNCTION SUBROUTINE RESULT IF THEN ELSE ENDIF DO WHILE SELECT CASE "
    "DEFAULT RETURN STOP END BIND INTENT KIND LEN IN OUT INOUT ALLOCATE DEALLOCATE CALL";
  const char * types =
    "TYPE INTEGER REAL LOGICAL CHARACTER COMPLEX DOUBLE PRECISION CLASS";
  const char * constants = "TRUE FALSE";
  const char * dot_operators = "LT LE GT GE EQ NE AND OR NOT EQV NEQV";
  int decl = 0;
  int decl_item = 0;
  int decl_class = 0;
  int import_list = 0;
  int starts_type = 0;

  for (size_t i = 0; i < len;) {
    if (line[i] == '!') {
      _paint(sgrs, len, i, len, _sgr(g, "comment"));
      return;
    } else if (line[i] == '"' || line[i] == '\'') {
      size_t j = _fortran_quote_end(line, len, i);
      _paint(sgrs, len, i, j, _sgr(g, "string"));
      i = j;
    } else if (isdigit((unsigned char) line[i]) &&
               (i == 0 || !_word_char(line[i-1]))) {
      size_t j = _fortran_number_end(line, len, i);
      if (j == len || !_word_char(line[j])) _paint(sgrs, len, i, j, _sgr(g, "number"));
      i = j;
    } else if (line[i] == '.' && i + 1 < len && isalpha((unsigned char) line[i+1])) {
      size_t j = _fortran_dot_end(line, len, i);
      size_t k = i + 1;
      while (k < j && isalpha((unsigned char) line[k])) k++;
      const char * sgr = _word_in_ci(constants, line + i + 1, k - i - 1) ?
        _sgr(g, "number") : _word_in_ci(dot_operators, line + i + 1, k - i - 1) ?
        _sgr(g, "keyword") : _sgr(g, "operator");
      _paint(sgrs, len, i, j, sgr);
      i = j;
    } else if (_word_start(line[i])) {
      size_t j = i + 1;
      while (j < len && _word_char(line[j])) j++;
      const char * sgr = NULL;
      if (i == _lead(line, len) && _word_in_ci("TYPE", line + i, j - i)) {
        size_t k = j;
        while (k < len && isspace((unsigned char) line[k])) k++;
        starts_type = k >= len || line[k] != '(';
      }
      if (decl_class && decl_item) {
        sgr = _sgr(g, "class");
        decl_item = 0;
      } else if (decl_item) {
        sgr = _sgr(g, "variable");
        decl_item = 0;
      } else if (import_list) sgr = _sgr(g, "builtin");
      else if (_fortran_after(line, i, "FUNCTION SUBROUTINE")) sgr = _sgr(g, "function");
      else if (_fortran_after(line, i, "TYPE")) sgr = _sgr(g, "class");
      else if (_word_in_ci(types, line + i, j - i)) sgr = _sgr(g, "type");
      else if (_word_in_ci(keywords, line + i, j - i)) sgr = _sgr(g, "keyword");
      else if (_word_in_ci(constants, line + i, j - i)) sgr = _sgr(g, "constant");
      else if (_call_ahead(line, len, j)) sgr = _sgr(g, "call");
      if (sgr != NULL) _paint(sgrs, len, i, j, sgr);
      i = j;
    } else {
      if (line[i] == ':' && !decl && _fortran_after(line, i, "ONLY")) import_list = 1;
      if (line[i] == ':' && i + 1 < len && line[i+1] == ':') {
        decl = 1;
        decl_class = starts_type;
        decl_item = 1;
        import_list = 0;
        _paint(sgrs, len, i, i + 2, _sgr(g, "operator"));
        i += 2;
        continue;
      }
      if (decl && line[i] == ',') decl_item = 1;
      if (line[i] == '=') decl_item = 0;
      if (strchr("-+*/%=!<>|&^~:.,;(){}[]", line[i]) != NULL)
        _paint(sgrs, len, i, i + 1, _sgr(g, "operator"));
      i++;
    }
  }
}

static void _default_highlight(grammar * g, const char * line, size_t len,
                               const char ** sgrs, int python) {
  const char * keywords =
    "if else for while do switch case default break continue return goto sizeof "
    "typedef struct union enum static extern const volatile inline def class "
    "import from as with try except finally raise lambda yield pass global "
    "nonlocal assert del in is and or not elif then fi esac function done";
  const char * types =
    "void char short int long float double signed unsigned size_t ssize_t bool "
    "FILE pid_t uint8_t uint16_t uint32_t uint64_t int8_t int16_t int32_t "
    "int64_t str bytes list dict tuple object self";
  const char * builtins =
    "echo printf read test cd pwd export unset local shift source grep sed awk "
    "find xargs mkdir rm cp mv cat sort uniq head tail wc date set open len range "
    "enumerate zip map filter print isinstance super";
  const char * constants = "NULL true false True False None stdin stdout stderr";
  size_t i0 = 0;
  size_t start = 0;
  size_t end = 0;

  if (g->block_comment) {
    size_t j = 0;
    while (j + 1 < len && !(line[j] == '*' && line[j+1] == '/')) j++;
    if (j + 1 >= len) { _paint(sgrs, len, 0, len, _sgr(g, "comment")); return; }
    i0 = j + 2;
    _paint(sgrs, len, 0, i0, _sgr(g, "comment"));
  }

  if (g->triple_quote != '\0') {
    size_t j = _triple_close(line, len, g->triple_quote);
    _paint(sgrs, len, 0, j, _sgr(g, "string"));
    if (j >= len) return;
    i0 = j;
  }

  if (!python && i0 == 0 && _preproc(line, len, &start, &end)) {
    _paint(sgrs, len, start, end, _sgr(g, "preproc"));
    _paint(sgrs, len, end, len, _sgr(g, "preprocarg"));
    return;
  }

  for (size_t i = i0; i < len;) {
    if (!python && line[i] == '/' && i + 1 < len && line[i+1] == '/') {
      _paint(sgrs, len, i, len, _sgr(g, "comment"));
      return;
    } else if (!python && line[i] == '/' && i + 1 < len && line[i+1] == '*') {
      size_t j = i + 2;
      while (j + 1 < len && !(line[j] == '*' && line[j+1] == '/')) j++;
      if (j + 1 < len) {
        _paint(sgrs, len, i, j + 2, _sgr(g, "comment"));
        i = j + 2;
      } else {
        _paint(sgrs, len, i, len, _sgr(g, "comment"));
        return;
      }
    } else if (line[i] == '#') {
      _paint(sgrs, len, i, len, _sgr(g, "comment"));
      return;
    } else if ((line[i] == '"' || line[i] == '\'') && _triple_at(line, len, i, line[i])) {
      int fstring = 0;
      size_t s = _string_prefix(line, i, &fstring);
      size_t j = _triple_end(line, len, i, line[i]);
      _paint(sgrs, len, i, j, _sgr(g, "string"));
      if (s < i) _paint(sgrs, len, s, i, _sgr(g, "stringtag"));
      if (fstring) _fstring_exprs(g, line, len, i, j, sgrs);
      if (j >= len) return;
      i = j;
    } else if (line[i] == '"' || line[i] == '\'' || line[i] == '`') {
      int fstring = 0;
      size_t s = _string_prefix(line, i, &fstring);
      size_t j = _quote_end(line, len, i);
      _paint(sgrs, len, i, j, _sgr(g, "string"));
      if (s < i) _paint(sgrs, len, s, i, _sgr(g, "stringtag"));
      if (fstring) _fstring_exprs(g, line, len, i, j, sgrs);
      if (!python && line[i] == '"') _command_subs(g, line, len, i, j, sgrs);
      i = j;
    } else if (line[i] == '@' && i + 1 < len && _word_start(line[i+1])) {
      size_t j = i + 2;
      while (j < len && _word_char(line[j])) j++;
      _paint(sgrs, len, i, j, _sgr(g, "decorator"));
      i = j;
    } else if (line[i] == '$') {
      size_t j = i + 1;
      if (j < len && line[j] == '{') {
        while (j < len && line[j++] != '}') {}
      } else if (j < len && (_word_char(line[j]) || strchr("#?*$!@", line[j]))) {
        if (_word_char(line[j])) {
          while (j < len && _word_char(line[j])) j++;
        } else {
          j++;
        }
      }
      _paint(sgrs, len, i, j, _sgr(g, "variable"));
      i = j;
    } else if (isdigit((unsigned char) line[i]) &&
               (i == 0 || !_word_char(line[i-1]))) {
      size_t j = _number_end(line, len, i);
      if (!python && (j == len || !_word_char(line[j]))) _paint(sgrs, len, i, j, _sgr(g, "number"));
      i = j;
    } else if (_word_start(line[i])) {
      size_t j = i + 1;
      while (j < len && _word_char(line[j])) j++;
      const char * sgr = NULL;
      if (!python && _word_in(keywords, line + i, j - i)) sgr = _sgr(g, "keyword");
      else if ((!python || (!g->python_depth && i == _lead(line, len))) && _assignment_ahead(line, len, i, j)) sgr = _sgr(g, "assign");
      else if (_after_class(line, i)) sgr = _sgr(g, "class");
      else if (_after_def(line, i)) sgr = _sgr(g, "function");
      else if (python) sgr = _python_name(g, line, i, j);
      else if (_call_ahead(line, len, j)) sgr = _sgr(g, "call");
      else if (_word_in(types, line + i, j - i)) sgr = _sgr(g, "type");
      else if (_word_in(builtins, line + i, j - i)) sgr = _sgr(g, "builtin");
      else if (_word_in(constants, line + i, j - i)) sgr = _sgr(g, "constant");
      if (sgr != NULL) _paint(sgrs, len, i, j, sgr);
      i = j;
    } else {
      if (strchr("-+*/%=!<>|&^~:.,;(){}[]", line[i]) != NULL)
        _paint(sgrs, len, i, i + 1, _sgr(g, "operator"));
      i++;
    }
  }
}

static void _word(const char ** sgrs, const char * line, size_t len,
                  const char * word, const char * sgr, int * attrs, int prose) {
  size_t n = strlen(word);
  if (n == 0 || n > len) return;
  for (size_t i = 0; i + n <= len; i++)
    if ((i == 0 || _boundary(line[i-1])) &&
        (i + n == len || _boundary(line[i+n])) &&
        memcmp(line + i, word, n) == 0) {
      _paint(sgrs, len, i, i + n, sgr);
      if (prose) _spell(attrs, i, i + n, 1);
    }
}

// Exclude escapes and interpolated code from an otherwise prose string.
static void _spell_string(const char * line, size_t start, size_t end,
                           int interpolation, int * attrs) {
  _spell(attrs, start, end, 1);
  for (size_t i = start; i < end; i++) {
    size_t j = i;
    if (line[i] == '\\') j = i + (i + 1 < end ? 2 : 1);
    else if (interpolation && line[i] == '{') {
      int depth = 1;
      for (j = i + 1; j < end && depth; j++) {
        if (line[j] == '{') depth++;
        if (line[j] == '}') depth--;
      }
    } else if (line[i] == '$' && i + 1 < end) {
      j = i + 1;
      if (line[j] == '{' || line[j] == '(') {
        char open = line[j], close = open == '{' ? '}' : ')';
        int depth = 1;
        for (j++; j < end && depth; j++) {
          if (line[j] == open) depth++;
          if (line[j] == close) depth--;
        }
      } else while (j < end && _word_char(line[j])) j++;
    }
    if (j > i) _spell(attrs, i, j, 0), i = j - 1;
  }
}

static size_t _swift_hash_end(const char * line, size_t len, size_t i) {
  while (i < len && line[i] == '#') i++;
  return i;
}

static size_t _swift_digits(const char * line, size_t len, size_t i, const char * digits) {
  while (i < len && line[i] && strchr(digits, line[i])) i++;
  return i;
}

static size_t _swift_number(const char * line, size_t len, size_t i) {
  const char * decimal = "0123456789_", * digits = decimal;
  char base = i + 1 < len && line[i] == '0' ? line[i + 1] : 0;
  if (base == 'b') digits = "01_";
  if (base == 'o') digits = "01234567_";
  if (base == 'x') digits = "0123456789abcdefABCDEF_";
  if (digits != decimal) i += 2;
  i = _swift_digits(line, len, i, digits);
  if (digits != decimal && base != 'x') return i;
  if (i + 1 < len && line[i] == '.' && line[i + 1] && strchr(digits, line[i + 1]))
    i = _swift_digits(line, len, i + 1, digits);
  if (i < len && line[i] && strchr(base == 'x' ? "pP" : "eE", line[i])) {
    size_t j = i + 1;
    if (j < len && (line[j] == '+' || line[j] == '-')) j++;
    if (j < len && isdigit((unsigned char) line[j])) i = _swift_digits(line, len, j, decimal);
  }
  return i;
}

// Scan through an ordinary or extended literal and retain multiline delimiters.
static size_t _swift_literal(grammar * g, const char * line, size_t len,
                             size_t i, char delimiter, size_t hashes, size_t quotes,
                             const char ** sgrs, int * attrs) {
  size_t prose = i;
  for (; i < len; i++) {
    if (line[i] == delimiter && (quotes == 1 || _triple_at(line, len, i, delimiter))) {
      size_t close = i + quotes;
      if (!hashes || _swift_hash_end(line, len, close) - close == hashes) {
        if (delimiter == '"') _spell(attrs, prose, i, 1);
        g->triple_quote = 0;
        g->swift_hashes = 0;
        return close + hashes;
      }
    }
    if (line[i] != '\\' || i + 1 == len) continue;
    size_t j = i + 1;
    if (delimiter == '"' && hashes) {
      j = _swift_hash_end(line, len, j);
      if (j - i - 1 != hashes || j == len) continue;
    }
    if (delimiter == '"') {
      _spell(attrs, prose, i, 1);
      if (line[j] == '(') {
        size_t depth = 1;
        for (j++; j < len && depth;) {
          if (line[j] == '"') j = _quote_end(line, len, j);
          else {
            if (line[j] == '(') depth++;
            if (line[j] == ')') depth--;
            j++;
          }
        }
        if (sgrs) _paint(sgrs, len, i, j, _sgr(g, "stringtag"));
      } else j++;
      prose = j;
    } else j++;
    i = j - 1;
  }
  if (delimiter == '"') _spell(attrs, prose, len, 1);
  return len;
}

static void _swift_scan(grammar * g, const char * line, size_t len,
                        const char ** sgrs, int * attrs, char * code) {
  const char * class_words = "actor class enum extension protocol struct typealias associatedtype";
  const char * keywords =
    "any as async await borrowing break case catch consuming continue convenience copy default "
    "defer deinit didSet do dynamic each else fallthrough fileprivate final for func get guard if "
    "import in indirect infix init inout internal is isolated lazy let macro mutating nonisolated "
    "nonmutating open operator optional override package postfix precedencegroup prefix private "
    "public repeat required rethrows return self set some static subscript super switch throw throws "
    "try unowned var weak where while willSet yield";
  const char * types =
    "Any AnyObject Array Bool Character Dictionary Double Float Int Int8 Int16 Int32 Int64 "
    "Never Optional Result Self Set String UInt UInt8 UInt16 UInt32 UInt64 Void";
  const char * declaration = NULL;
  for (size_t i = 0; i < len;) {
    size_t start = i, mark = g->triple_quote ? i : _swift_hash_end(line, len, i);
    char c = line[i], next = i + 1 < len ? line[i + 1] : 0;
    char delimiter = mark < len ? line[mark] : 0;
    const char * scope = NULL;
    if (g->block_comment || (!g->triple_quote && c == '/' && next == '*')) {
      if (!g->block_comment) g->block_comment = 1, i += 2;
      size_t prose = i;
      while (i + 1 < len && g->block_comment) {
        if (line[i] == '/' && line[i + 1] == '*') g->block_comment++, i += 2;
        else if (line[i] == '*' && line[i + 1] == '/') g->block_comment--, i += 2;
        else i++;
      }
      if (g->block_comment) i = len;
      _spell(attrs, prose, g->block_comment ? i : i - 2, 1);
      scope = "comment";
    } else if (g->triple_quote || delimiter == '"' || (mark > i && delimiter == '/')) {
      size_t hashes = g->triple_quote ? g->swift_hashes : mark - i;
      size_t quotes = 1;
      if (g->triple_quote) {
        delimiter = g->triple_quote;
        quotes = delimiter == '"' ? 3 : 1;
      } else {
        if (delimiter == '"' && _triple_at(line, len, mark, delimiter)) quotes = 3;
        i = mark + quotes;
        size_t j = i;
        while (j < len && isspace((unsigned char) line[j])) j++;
        if (quotes == 3 || (delimiter == '/' && j == len)) {
          g->triple_quote = delimiter;
          g->swift_hashes = hashes;
        }
      }
      i = _swift_literal(g, line, len, i, delimiter, hashes, quotes, sgrs, attrs);
      scope = "string";
    } else if (c == '/' && next == '/') {
      _spell(attrs, i + 2, len, 1);
      i = len;
      scope = "comment";
    } else if (c == '`') {
      i = _quote_end(line, len, i);
      scope = declaration;
      declaration = NULL;
    } else if (!sgrs) i++;
    else if ((c == '#' || c == '@' || c == '$') && _word_char(next)) {
      while (++i < len && _word_char(line[i])) {}
      scope = c == '#' ? "preproc" : c == '@' ? "decorator" : "variable";
    } else if (isdigit((unsigned char) c)) {
      i = _swift_number(line, len, i);
      scope = "number";
    } else if (_word_start(c)) {
      while (++i < len && _word_char(line[i])) {}
      const char * word = line + start;
      size_t n = i - start;
      if (_word_in(class_words, word, n)) scope = "keyword", declaration = "class";
      else if (_word_in("func macro", word, n)) scope = "keyword", declaration = "function";
      else if (_word_in(keywords, word, n)) scope = "keyword", declaration = NULL;
      else if (declaration) scope = declaration, declaration = NULL;
      else if (_word_in(types, word, n)) scope = "type";
      else if (_word_in("true false nil", word, n)) scope = "constant";
      else if (_call_ahead(line, len, i)) scope = "call";
    } else {
      if (c && strchr("-+*/%=!<>|&^~?:.,;(){}[]\\", c)) scope = "operator";
      i++;
    }
    if (code && scope && (!strcmp(scope, "comment") || !strcmp(scope, "string")))
      memset(code + start, *scope == 'c' ? ' ' : 'x', i - start);
    if (sgrs && scope) _paint(sgrs, len, start, i, _sgr(g, scope));
  }
}

// Advance the same lexical state for viewport checkpoints and prose spans.
void grammar_advance(grammar * g, const char * path, const char * line,
                     size_t len, int * attrs, char * code) {
  if (_suffix(path, ".swift")) {
    _swift_scan(g, line, len, NULL, attrs, code);
    return;
  }
  if (_markdown_path(path) || path == NULL) {
    size_t lead = _lead(line, len);
    char fence = lead < len ? line[lead] : 0;
    if ((fence == '`' || fence == '~') && lead + 2 < len &&
        line[lead+1] == fence && line[lead+2] == fence) {
      if (!g->markdown_fence) g->markdown_fence = fence;
      else if (g->markdown_fence == fence) g->markdown_fence = 0;
      return;
    }
    if (g->markdown_fence) return;
    _spell(attrs, 0, len, 1);
    for (size_t i = 0; i < len; i++) {
      if (line[i] == '`') {
        size_t count = 1, j;
        while (i + count < len && line[i+count] == '`') count++;
        for (j = i + count; j < len; j++) {
          size_t k = 0;
          while (j + k < len && line[j+k] == '`') k++;
          if (k == count) { j += k; break; }
          if (k) j += k - 1;
        }
        _spell(attrs, i, j, 0);
        i = j ? j - 1 : i;
      } else if (line[i] == ']' && i + 1 < len && line[i+1] == '(') {
        size_t j = i + 2;
        int depth = 1;
        for (; j < len && depth; j++) {
          if (line[j] == '(') depth++;
          if (line[j] == ')') depth--;
        }
        _spell(attrs, i, j, 0);
        i = j - 1;
      }
    }
    return;
  }
  int python = _suffix(path, ".py") || _suffix(path, ".pyw");
  int shell = _suffix(path, ".sh") || _suffix(path, ".bash") || _suffix(path, ".zsh");
  int fortran = _fortran_path(path);
  int c_style = !python && !shell && !fortran;
  const char * base = strrchr(path, '/');
  base = base ? base + 1 : path;
  const char * ext = strrchr(base, '.');
  // Unrecognized extensions retain the editor's existing mixed code highlighting.
  int generic = !ext || !_word_in("c h cpp cc hpp m mm js jsx ts tsx java go rs css py pyw sh bash zsh f90", ext + 1, strlen(ext + 1));
  int triple = python || generic;
  for (size_t i = 0; i < len;) {
    size_t start = i;
    char mask = ' ';
    if (g->block_comment) {
      size_t j = i;
      while (j + 1 < len && !(line[j] == '*' && line[j+1] == '/')) j++;
      int closed = j + 1 < len;
      _spell(attrs, i, closed ? j : len, 1);
      i = closed ? j + 2 : len;
      g->block_comment = !closed;
    } else if (g->triple_quote) {
      mask = 'x';
      size_t j = _triple_close(line + i, len - i, g->triple_quote) + i;
      int closed = j >= i + 3 && _triple_at(line, len, j - 3, g->triple_quote);
      _spell_string(line, i, closed ? j - 3 : len, g->string_interpolation, attrs);
      if (closed) g->triple_quote = g->string_interpolation = 0;
      i = j;
    } else if ((c_style && i + 1 < len && line[i] == '/' && line[i+1] == '/') ||
               ((python || shell || generic) && line[i] == '#') || (fortran && line[i] == '!')) {
      _spell(attrs, i + (c_style ? 2 : 1), len, 1);
      i = len;
    } else if (c_style && i + 1 < len && line[i] == '/' && line[i+1] == '*') {
      g->block_comment = 1;
      i += 2;
    } else if (line[i] == '\'' || line[i] == '"' || (c_style && line[i] == '`')) {
      mask = 'x';
      char quote = line[i];
      int interpolation = 0;
      if (triple) _string_prefix(line, i, &interpolation);
      if (triple && _triple_at(line, len, i, quote)) {
        g->triple_quote = quote;
        g->string_interpolation = interpolation;
        i += 3;
      } else {
        size_t j = fortran ? _fortran_quote_end(line, len, i) : _quote_end(line, len, i);
        int closed = j > i + 1 && line[j-1] == quote;
        _spell_string(line, i + 1, closed ? j - 1 : j, interpolation, attrs);
        i = j;
      }
    } else {
      if (python && line[i]) {
        if (strchr("([{", line[i])) g->python_depth++;
        else if (g->python_depth && strchr(")]}", line[i])) g->python_depth--;
      }
      i++;
      continue;
    }
    if (code) memset(code + start, mask, i - start);
  }
}

int grammar_highlight(grammar * g, const char * path, const char * line,
                      size_t len, grammar_span * spans, int max_spans) {
  if (len == 0 || max_spans <= 0) return 0;
  const char ** sgrs = calloc(len, sizeof(*sgrs));
  int * attrs = calloc(len, sizeof(*attrs));
  if (sgrs == NULL || attrs == NULL) {
    free(sgrs);
    free(attrs);
    return -1;
  }

  int swift = g->is_default && _suffix(path, ".swift");
  if (swift)
    _swift_scan(g, line, len, sgrs, attrs, NULL);
  else if (g->is_default && _markdown_path(path))
    _document_highlight(g, path, line, len, sgrs, attrs);
  else if (g->is_default && _fortran_path(path))
    _fortran_highlight(g, line, len, sgrs);
  else if (g->is_default)
    _default_highlight(g, line, len, sgrs, _suffix(path, ".py") || _suffix(path, ".pyw"));
  for (int i = 0; !g->is_default && i < g->n_rules; i++) {
    const char * sgr = _sgr(g, g->rules[i].scope);
    int prose = !strcmp(g->rules[i].scope, "comment") || !strcmp(g->rules[i].scope, "string");
    if (g->rules[i].word) {
      _word(sgrs, line, len, g->rules[i].regex, sgr, attrs, prose);
    } else {
      int n = len < INT_MAX ? (int) len + 1 : INT_MAX;
      int * starts = NULL;
      int * ends = NULL;
      matchan(g->rules[i].regex, line, len, &n, &starts, &ends);
      for (int j = 0; j < n; j++)
        if (starts[j] >= 0 && ends[j] > starts[j]) {
          _paint(sgrs, len, (size_t) starts[j], (size_t) ends[j], sgr);
          if (prose) _spell(attrs, (size_t)starts[j], (size_t)ends[j] < len ? (size_t)ends[j] : len, 1);
        }
      free(starts);
    }
  }

  if (g->is_default && !swift) grammar_advance(g, path, line, len, attrs, NULL);

  int n_spans = 0;
  for (size_t i = 0; i < len && n_spans < max_spans; i++) {
    if (sgrs[i] == NULL && attrs[i] == 0) continue;
    spans[n_spans].start = i;
    spans[n_spans].sgr = sgrs[i];
    spans[n_spans].attr = attrs[i];
    while (i < len && sgrs[i] == spans[n_spans].sgr &&
           attrs[i] == spans[n_spans].attr) i++;
    spans[n_spans].end = i--;
    n_spans++;
  }

  free(sgrs);
  free(attrs);
  return n_spans;
}

int grammar_match(grammar * g, const char * line, size_t len,
                  int * start, int * end, const char ** sgr) {
  grammar_span span;
  int n = grammar_highlight(g, NULL, line, len, &span, 1);
  if (n <= 0) return n;
  *start = (int) span.start;
  *end = (int) span.end;
  *sgr = span.sgr;
  return 1;
}
