#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "tree_sitter/parser.h"

enum {
    MAX_HEREDOCS = 10,
    DEL_SPACE = 512,
    SERIALIZED_HEADER_SIZE = 12,
    KEYWORD_CAPACITY = 13,
    MAX_INDENT = 255,
    DIRECTIVE_KEY_CAPACITY = 16,
    CHECK_DIRECTIVE_LEN = 5,
    ESCAPE_DIRECTIVE_LEN = 6,
    SYNTAX_DIRECTIVE_LEN = 6,
    MAX_WINDOWS_WCHAR_CODEPOINT = 0xFFFF,
};

typedef struct {
    bool in_heredoc;
    bool stripping_heredoc;
    // Whether a delimiter is missing, so that the heredocs end before the next
    // instruction.
    bool heredoc_unfinished;
    // Whether a heredoc ended before an instruction without its delimiter. The
    // next token is then an empty line ending.
    bool newline_missing;
    bool directive_allowed;
    bool escape_seen;
    // Whether the last line ended with a line continuation, maybe followed by
    // comment lines.
    bool continued;
    // Whether the last token is a comment that has its own line.
    bool after_comment;
    // Whether the parser skipped a line ending to recover from an error.
    bool skipping;
    // The number of blanks at the start of the line. It tells whether a
    // character is the first of its line, even after tokens that the scanner
    // does not see.
    unsigned indent;
    // The quote left open by the shell text of the previous lines, or 0.
    int32_t quote;
    int32_t escape_char;
    unsigned heredoc_count;
    char *heredocs[MAX_HEREDOCS];
} scanner_state;

enum TokenType {
    COMMENT,
    COMMENT_NEWLINE,
    LINE_CONTINUATION,
    REQUIRED_LINE_CONTINUATION,
    MISSING_LINE_CONTINUATION,
    NEWLINE,
    SHELL_START,
    RUN_START,
    HEALTHCHECK_START,
    SHELL_TEXT,
    HEREDOC_MARKER,
    HEREDOC_TEXT,
    HEREDOC_END,
    HEREDOC_MISSING_END,
    HEREDOC_NL,
    LITERAL_DOLLAR,
    HASH_OPERATOR,
    KEYWORD_TERMINATOR,
    SKIPPED_CHARACTER,
    ERROR_SENTINEL,
};

typedef struct {
    const char *key;
    unsigned key_len;
    int32_t value;
    unsigned value_len;
} parser_directive;

static char serialize_bool(bool value) {
    if (value) {
        return (char)1;
    }
    return (char)0;
}

static bool deserialize_bool(char value) { return value != '\0'; }

static char serialize_char(int32_t value) { return (char)(unsigned char)value; }

static int32_t deserialize_char(char value) {
    return (int32_t)(unsigned char)value;
}

void *tree_sitter_containerfile_external_scanner_create() {
    scanner_state *state = malloc(sizeof(scanner_state));
    if (!state) {
        return NULL;
    }
    memset(state, 0, sizeof(scanner_state));
    state->directive_allowed = true;
    state->escape_char = '\\';
    return state;
}

static void clear_heredocs(scanner_state *state) {
    for (unsigned i = 0; i < MAX_HEREDOCS; i++) {
        if (state->heredocs[i]) {
            free(state->heredocs[i]);
            state->heredocs[i] = NULL;
        }
    }

    state->heredoc_count = 0;
    state->in_heredoc = false;
    state->stripping_heredoc = false;
    state->heredoc_unfinished = false;
}

void tree_sitter_containerfile_external_scanner_destroy(void *payload) {
    if (!payload) {
        return;
    }

    scanner_state *state = payload;
    clear_heredocs(state);
    free(state);
}

unsigned tree_sitter_containerfile_external_scanner_serialize(void *payload,
                                                           char *buffer) {
    scanner_state *state = payload;

    unsigned pos = 0;
    buffer[pos++] = serialize_bool(state->in_heredoc);
    buffer[pos++] = serialize_bool(state->stripping_heredoc);
    buffer[pos++] = serialize_bool(state->heredoc_unfinished);
    buffer[pos++] = serialize_bool(state->newline_missing);
    buffer[pos++] = serialize_bool(state->directive_allowed);
    buffer[pos++] = serialize_bool(state->escape_seen);
    buffer[pos++] = serialize_bool(state->continued);
    buffer[pos++] = serialize_bool(state->after_comment);
    buffer[pos++] = serialize_bool(state->skipping);
    buffer[pos++] = serialize_char((int32_t)state->indent);
    buffer[pos++] = serialize_char(state->quote);
    buffer[pos++] = serialize_char(state->escape_char);

    for (unsigned i = 0; i < state->heredoc_count; i++) {
        // Add the ending null byte to the length since we'll have to copy it as
        // well.
        unsigned len = strlen(state->heredocs[i]) + 1;

        // If we run out of space, just drop the heredocs that don't fit.
        // We need at least len + 1 bytes space since we'll copy len bytes below
        // and later add a null byte at the end.
        if (pos + len + 1 > TREE_SITTER_SERIALIZATION_BUFFER_SIZE) {
            break;
        }

        memcpy(&buffer[pos], state->heredocs[i], len);
        pos += len;
    }

    // Add a null byte at the end to make it easy to detect.
    buffer[pos++] = 0;
    return pos;
}

void tree_sitter_containerfile_external_scanner_deserialize(void *payload,
                                                         const char *buffer,
                                                         unsigned length) {
    scanner_state *state = payload;
    clear_heredocs(state);

    state->newline_missing = false;
    state->directive_allowed = true;
    state->escape_seen = false;
    state->continued = false;
    state->after_comment = false;
    state->skipping = false;
    state->indent = 0;
    state->quote = 0;
    state->escape_char = '\\';

    if (length < SERIALIZED_HEADER_SIZE) {
        return;
    }

    unsigned pos = 0;
    state->in_heredoc = deserialize_bool(buffer[pos++]);
    state->stripping_heredoc = deserialize_bool(buffer[pos++]);
    state->heredoc_unfinished = deserialize_bool(buffer[pos++]);
    state->newline_missing = deserialize_bool(buffer[pos++]);

    state->directive_allowed = deserialize_bool(buffer[pos++]);
    state->escape_seen = deserialize_bool(buffer[pos++]);
    state->continued = deserialize_bool(buffer[pos++]);
    state->after_comment = deserialize_bool(buffer[pos++]);
    state->skipping = deserialize_bool(buffer[pos++]);
    state->indent = (unsigned)deserialize_char(buffer[pos++]);
    state->quote = deserialize_char(buffer[pos++]);
    state->escape_char = deserialize_char(buffer[pos++]);
    if (state->escape_char != '\\' && state->escape_char != '`') {
        state->escape_char = '\\';
    }

    unsigned heredoc_count = 0;
    for (unsigned i = 0; i < MAX_HEREDOCS && pos < length; i++) {
        const char *end = memchr(&buffer[pos], '\0', length - pos);
        if (!end) {
            break;
        }

        unsigned len = end - &buffer[pos];

        // We found the ending null byte which means that we're done.
        if (len == 0) {
            break;
        }

        // Account for the ending null byte in strings (again).
        len++;
        char *heredoc = malloc(len);
        if (!heredoc) {
            break;
        }
        memcpy(heredoc, &buffer[pos], len);
        state->heredocs[i] = heredoc;
        heredoc_count++;

        pos += len;
    }

    state->heredoc_count = heredoc_count;
}

static bool is_inline_space(int32_t codepoint) {
    return (codepoint != '\0' && codepoint != '\n' && codepoint != '\r' &&
            codepoint <= MAX_WINDOWS_WCHAR_CODEPOINT &&
            iswspace(codepoint) != 0) != 0;
}

static bool is_directive_space(int32_t codepoint) {
    return (codepoint == ' ' || codepoint == '\t') != 0;
}

static bool is_ascii_alpha(int32_t codepoint) {
    return ((codepoint >= 'a' && codepoint <= 'z') ||
            (codepoint >= 'A' && codepoint <= 'Z')) != 0;
}

static int32_t to_lower_ascii(int32_t codepoint) {
    return codepoint >= 'A' && codepoint <= 'Z'
               ? codepoint - 'A' + 'a'
               : codepoint;
}

static bool is_line_end(TSLexer *lexer) {
    return (lexer->lookahead == '\n' || lexer->lookahead == '\r' ||
            lexer->eof(lexer)) != 0;
}

static void skip_inline_whitespace(TSLexer *lexer) {
    while (is_inline_space(lexer->lookahead)) {
        lexer->advance(lexer, true);
    }
}

static void push_heredoc(scanner_state *state, char *delimiter) {
    if (state->heredoc_count == 0) {
        state->heredoc_count = 1;
        state->heredocs[0] = delimiter;
        state->stripping_heredoc = delimiter[0] == '-';
    } else if (state->heredoc_count >= MAX_HEREDOCS) {
        free(delimiter);
    } else {
        state->heredocs[state->heredoc_count++] = delimiter;
    }
}

static void pop_heredoc(scanner_state *state) {
    if (state->heredoc_count == 0) {
        return;
    }

    free(state->heredocs[0]);

    for (unsigned i = 1; i < state->heredoc_count; i++) {
        state->heredocs[i - 1] = state->heredocs[i];
    }
    state->heredocs[state->heredoc_count - 1] = NULL;
    state->heredoc_count--;

    if (state->heredoc_count > 0) {
        state->stripping_heredoc = state->heredocs[0][0] == '-';
    } else {
        state->in_heredoc = false;
        state->stripping_heredoc = false;
        state->heredoc_unfinished = false;
    }
}

static void close_directive_prologue(scanner_state *state) {
    state->directive_allowed = false;
}

static bool consume_line_end(TSLexer *lexer) {
    if (lexer->lookahead == '\r') {
        lexer->advance(lexer, false);
        if (lexer->lookahead == '\n') {
            lexer->advance(lexer, false);
        }
        return true;
    }

    if (lexer->lookahead == '\n') {
        lexer->advance(lexer, false);
        return true;
    }

    return false;
}

// End the token at the start of a line, and record the indentation of that
// line. The blank lines that follow a line continuation are part of it.
static void start_line(scanner_state *state, TSLexer *lexer) {
    unsigned indent = 0;
    lexer->mark_end(lexer);
    for (;;) {
        indent = 0;
        while (is_inline_space(lexer->lookahead)) {
            lexer->advance(lexer, false);
            indent++;
        }
        if (!state->continued || !consume_line_end(lexer)) {
            break;
        }
        lexer->mark_end(lexer);
    }
    state->indent = indent < MAX_INDENT ? indent : MAX_INDENT;
}

static bool is_first_of_line(scanner_state *state, TSLexer *lexer) {
    return lexer->get_column(lexer) == state->indent;
}

static void consume_to_line_end(TSLexer *lexer) {
    while (!is_line_end(lexer)) {
        lexer->advance(lexer, false);
    }
}

// Tell whether the line is the delimiter of the given heredoc. The first
// character of the heredoc tells whether it strips the leading tabs.
static bool is_delimiter_line(const char *heredoc, TSLexer *lexer) {
    while (heredoc[0] == '-' && lexer->lookahead == '\t') {
        lexer->advance(lexer, false);
    }
    for (heredoc++; *heredoc; heredoc++) {
        if (serialize_char(lexer->lookahead) != *heredoc ||
            is_line_end(lexer)) {
            return false;
        }
        lexer->advance(lexer, false);
    }
    return is_line_end(lexer);
}

static bool has_all_delimiters(scanner_state *state, TSLexer *lexer) {
    unsigned found = 0;
    while (found < state->heredoc_count) {
        if (is_delimiter_line(state->heredocs[found], lexer)) {
            found++;
        }
        consume_to_line_end(lexer);
        if (!consume_line_end(lexer)) {
            break;
        }
    }
    return found == state->heredoc_count;
}

// Instruction keywords, in upper case. CROSS stands for the CROSS_BUILD ones.
static const char *const KEYWORDS[] = {
    "FROM",       "RUN",         "CMD",        "LABEL",      "EXPOSE",
    "ENV",        "ADD",         "COPY",       "ENTRYPOINT", "VOLUME",
    "USER",       "WORKDIR",     "ARG",        "ONBUILD",    "STOPSIGNAL",
    "HEALTHCHECK", "SHELL",      "MAINTAINER", "CROSS",
};

// Tell whether the text starts with an instruction keyword in upper case,
// followed by a blank.
static bool starts_with_keyword(const char *text) {
    for (unsigned i = 0; i < sizeof(KEYWORDS) / sizeof(KEYWORDS[0]); i++) {
        const char *keyword = KEYWORDS[i];
        unsigned len = 0;
        while (keyword[len] && text[len] == keyword[len]) {
            len++;
        }
        if (!keyword[len] && is_directive_space(text[len])) {
            return true;
        }
    }
    return false;
}

// Scan an instruction keyword that ends with a blank. In any case, also accept
// lower case letters, and a keyword at the end of its line.
static bool scan_keyword(TSLexer *lexer, bool any_case) {
    char word[KEYWORD_CAPACITY + 1];
    unsigned len = 0;
    while (len < KEYWORD_CAPACITY - 1 && is_ascii_alpha(lexer->lookahead) &&
           (any_case || lexer->lookahead <= 'Z')) {
        word[len] = serialize_char(lexer->lookahead);
        if (any_case && word[len] >= 'a') {
            word[len] = (char)(word[len] - 'a' + 'A');
        }
        len++;
        lexer->advance(lexer, false);
    }
    bool ends = is_inline_space(lexer->lookahead) ||
                (any_case && (is_line_end(lexer) || lexer->lookahead == '_' ||
                              lexer->lookahead == '\\' ||
                              lexer->lookahead == '`'));
    word[len] = ' ';
    word[len + 1] = '\0';
    return ends && starts_with_keyword(word);
}

// Tell whether the next line goes on with the instruction of the previous line,
// although that one does not end with a line continuation. A line can only
// start with an instruction, so this never happens in a valid file. Only
// accept the lines that look like the rest of an instruction: they are
// indented, or start with an operator of the shell.
static bool is_continuation_missing(scanner_state *state, TSLexer *lexer) {
    unsigned indent = state->indent;
    while (lexer->lookahead == '#') {
        consume_to_line_end(lexer);
        consume_line_end(lexer);
        for (indent = 0; is_inline_space(lexer->lookahead); indent++) {
            lexer->advance(lexer, false);
        }
    }
    if (is_line_end(lexer)) {
        return false;
    }
    if (!is_ascii_alpha(lexer->lookahead)) {
        return indent > 0 || lexer->lookahead == '&' ||
               lexer->lookahead == '|' || lexer->lookahead == ';';
    }
    return indent > 0 && !scan_keyword(lexer, true);
}

static bool scan_newline(scanner_state *state, TSLexer *lexer, int symbol,
                         bool may_continue) {
    if (!consume_line_end(lexer)) {
        return false;
    }

    close_directive_prologue(state);
    state->continued = false;
    state->quote = 0;
    if (symbol == HEREDOC_NL) {
        state->in_heredoc = true;
        lexer->mark_end(lexer);
        state->heredoc_unfinished = !has_all_delimiters(state, lexer);
    } else {
        start_line(state, lexer);
        if (may_continue && is_continuation_missing(state, lexer)) {
            state->continued = true;
            lexer->result_symbol = MISSING_LINE_CONTINUATION;
            return true;
        }
        // An instruction that does not accept heredocs ignores their markers.
        clear_heredocs(state);
    }
    lexer->result_symbol = symbol;
    return true;
}

// Consume a line continuation after its escape character.
static bool consume_continuation_end(TSLexer *lexer) {
    while (lexer->lookahead == ' ' || lexer->lookahead == '\t') {
        lexer->advance(lexer, false);
    }
    return consume_line_end(lexer);
}

static bool scan_json_escape_sequence(TSLexer *lexer) {
    if (lexer->lookahead == 'u') {
        lexer->advance(lexer, false);
        for (unsigned i = 0; i < 4; i++) {
            if (!iswxdigit(lexer->lookahead)) {
                return false;
            }
            lexer->advance(lexer, false);
        }
        return true;
    }

    if (lexer->lookahead == '\0' || !strchr("\"\\/bfnrt", lexer->lookahead)) {
        return false;
    }
    lexer->advance(lexer, false);
    return true;
}

// Scan a string of a JSON array. The next_line argument tells whether the lexer
// went past the first line of the array.
static bool scan_json_string(scanner_state *state, TSLexer *lexer,
                             bool *next_line) {
    if (lexer->lookahead != '"') {
        return false;
    }
    bool first_line = !*next_line;
    lexer->advance(lexer, false);
    while (!is_line_end(lexer)) {
        int32_t current = lexer->lookahead;
        if (current == state->escape_char && first_line) {
            lexer->mark_end(lexer);
        }
        lexer->advance(lexer, false);
        if (current == '"') {
            return true;
        }
        if (current == state->escape_char &&
            (is_directive_space(lexer->lookahead) || is_line_end(lexer)) &&
            consume_continuation_end(lexer)) {
            *next_line = true;
            break;
        }
        if (current == '\\' && !scan_json_escape_sequence(lexer)) {
            break;
        }
    }
    if (first_line) {
        state->quote = '"';
    }
    return false;
}

// Skip the blank lines and the comment lines that follow a line continuation.
static void skip_ignored_lines(TSLexer *lexer) {
    do {
        while (is_directive_space(lexer->lookahead)) {
            lexer->advance(lexer, false);
        }
        if (lexer->lookahead == '#') {
            consume_to_line_end(lexer);
        }
    } while (consume_line_end(lexer));
}

// Skip the blanks and the line continuations between the tokens of an array,
// with the blank lines and the comment lines that follow a line continuation.
// Return whether the lexer is still in the array, rather than in shell text
// that starts with an escape character. The token of the shell text ends on the
// first line.
static bool skip_json_blanks(scanner_state *state, TSLexer *lexer,
                             bool *next_line) {
    if (!*next_line) {
        lexer->mark_end(lexer);
    }
    for (;;) {
        while (is_directive_space(lexer->lookahead)) {
            lexer->advance(lexer, false);
        }
        if (lexer->lookahead != state->escape_char) {
            return true;
        }
        lexer->advance(lexer, false);
        if (!consume_continuation_end(lexer)) {
            return false;
        }
        *next_line = true;
        skip_ignored_lines(lexer);
    }
}

// Tell whether a command that starts with a bracket is a valid JSON array.
// Docker reads it as shell text when it is not.
static bool scan_array(scanner_state *state, TSLexer *lexer, bool *next_line) {
    lexer->advance(lexer, false);
    for (bool first = true;; first = false) {
        if (!skip_json_blanks(state, lexer, next_line)) {
            return false;
        }
        if (first && lexer->lookahead == ']') {
            break;
        }
        if (!scan_json_string(state, lexer, next_line) ||
            !skip_json_blanks(state, lexer, next_line)) {
            return false;
        }
        if (lexer->lookahead == ']') {
            break;
        }
        if (lexer->lookahead != ',') {
            return false;
        }
        lexer->advance(lexer, false);
    }
    lexer->advance(lexer, false);
    return skip_json_blanks(state, lexer, next_line) && is_line_end(lexer);
}

static bool is_parser_directive(scanner_state *state,
                                const parser_directive *directive) {
    if (directive->key_len == ESCAPE_DIRECTIVE_LEN &&
        memcmp(directive->key, "escape", ESCAPE_DIRECTIVE_LEN) == 0) {
        if (directive->value_len != 1 || state->escape_seen ||
            (directive->value != '\\' && directive->value != '`')) {
            return false;
        }
        state->escape_char = directive->value;
        state->escape_seen = true;
        return true;
    }

    if (directive->value_len == 0) {
        return false;
    }
    if (directive->key_len == SYNTAX_DIRECTIVE_LEN &&
        memcmp(directive->key, "syntax", SYNTAX_DIRECTIVE_LEN) == 0) {
        return true;
    }

    return (directive->key_len == CHECK_DIRECTIVE_LEN &&
            memcmp(directive->key, "check", CHECK_DIRECTIVE_LEN) == 0) != 0;
}

static bool parse_directive_header(TSLexer *lexer, parser_directive *directive,
                                   char *key, unsigned key_capacity) {
    unsigned key_len = 0;
    int32_t value = 0;
    unsigned value_len = 0;

    while (is_directive_space(lexer->lookahead)) {
        lexer->advance(lexer, false);
    }

    while (is_ascii_alpha(lexer->lookahead)) {
        if (key_len < key_capacity) {
            key[key_len++] = (char)to_lower_ascii(lexer->lookahead);
        }
        lexer->advance(lexer, false);
    }

    while (is_directive_space(lexer->lookahead)) {
        lexer->advance(lexer, false);
    }

    if (key_len < key_capacity && lexer->lookahead == '=') {
        lexer->advance(lexer, false);
        while (is_directive_space(lexer->lookahead)) {
            lexer->advance(lexer, false);
        }

        while (!is_line_end(lexer) &&
               !is_directive_space(lexer->lookahead)) {
            if (value_len == 0) {
                value = lexer->lookahead;
            }
            value_len++;
            lexer->advance(lexer, false);
        }
    }

    directive->key = key;
    directive->key_len = key_len;
    directive->value = value;
    directive->value_len = value_len;

    return key_len < key_capacity;
}

static bool scan_comment(scanner_state *state, TSLexer *lexer) {
    if (lexer->lookahead != '#') {
        return false;
    }

    bool may_be_directive = (state->directive_allowed &&
                             lexer->get_column(lexer) == 0) != 0;
    bool directive = false;
    bool whole_line = is_first_of_line(state, lexer);
    char key[DIRECTIVE_KEY_CAPACITY];

    lexer->advance(lexer, false);

    if (may_be_directive) {
        parser_directive candidate;
        if (parse_directive_header(lexer, &candidate, key, sizeof(key))) {
            directive = is_parser_directive(state, &candidate);
        }
    }

    while (!is_line_end(lexer)) {
        lexer->advance(lexer, false);
    }

    if (!directive && state->directive_allowed) {
        close_directive_prologue(state);
    }

    // The line ending after a comment that has its own line does not end an
    // instruction that goes on after it.
    state->after_comment = whole_line;
    lexer->result_symbol = COMMENT;
    return true;
}

// Read the delimiter of a heredoc marker, and mark the end of the marker.
// Return the length of the delimiter with its first position, or 0 if it does
// not fit in the buffer.
static unsigned scan_delimiter(TSLexer *lexer, int32_t quote,
                               char *delimiter) {
    // We start recording the actual string at position 1 since we store whether
    // it's a stripping heredoc in the first position (with either a dash or a
    // space).
    unsigned del_idx = 1;

    // The length of the first word. A marker without its closing quote ends
    // there, so that the heredoc does not change while the quote is typed.
    unsigned word_len = 0;

    while (!is_line_end(lexer) &&
           (quote ? lexer->lookahead != quote : !iswspace(lexer->lookahead))) {
        if (word_len == 0 && iswspace(lexer->lookahead)) {
            word_len = del_idx;
            lexer->mark_end(lexer);
        }
        if (lexer->lookahead == '\\') {
            lexer->advance(lexer, false);

            if (is_line_end(lexer)) {
                return 0;
            }
        }

        if (del_idx > 0) {
            delimiter[del_idx++] = serialize_char(lexer->lookahead);
        }
        lexer->advance(lexer, false);

        // If we run out of space, stop recording the delimiter but keep
        // advancing the lexer so the failed external token leaves the parser
        // at a consistent error point. Reserve two bytes: one for the strip
        // indicator and one for the terminating null byte.
        if (del_idx >= DEL_SPACE - 2) {
            del_idx = 0;
        }
    }

    if (quote && lexer->lookahead != quote && word_len > 0) {
        del_idx = word_len;
    } else {
        if (quote && lexer->lookahead == quote) {
            lexer->advance(lexer, false);
        }
        lexer->mark_end(lexer);
    }

    return del_idx;
}

// Scan the rest of a heredoc marker, after its two angle brackets.
static bool scan_marker_end(scanner_state *state, TSLexer *lexer) {
    close_directive_prologue(state);

    bool stripping = false;
    if (lexer->lookahead == '-') {
        stripping = true;
        lexer->advance(lexer, false);
    }

    int32_t quote = 0;
    if (lexer->lookahead == '"' || lexer->lookahead == '\'') {
        quote = lexer->lookahead;
        lexer->advance(lexer, false);
    }

    // Reserve a reasonable amount of space for the heredoc delimiter string.
    // Most heredocs (like EOF, EOT, EOS, FILE, etc.) are pretty short so we'll
    // usually only need a few bytes. We're also limited to less than 1024 bytes
    // by tree-sitter since our state has to fit in
    // TREE_SITTER_SERIALIZATION_BUFFER_SIZE.
    char delimiter[DEL_SPACE];
    unsigned del_len = scan_delimiter(lexer, quote, delimiter);
    if (del_len <= 1) {
        return false;
    }

    delimiter[0] = ' ';
    if (stripping) {
        delimiter[0] = '-';
    }
    delimiter[del_len] = '\0';

    // We copy the delimiter string to the heap here since we can't store our
    // stack-allocated string in our state (which is stored on the heap).
    char *del_copy = malloc(del_len + 1);
    if (!del_copy) {
        return false;
    }
    memcpy(del_copy, delimiter, del_len + 1);

    push_heredoc(state, del_copy);

    lexer->result_symbol = HEREDOC_MARKER;
    return true;
}

static bool scan_marker(scanner_state *state, TSLexer *lexer) {
    skip_inline_whitespace(lexer);

    for (unsigned i = 0; i < 2; i++) {
        if (lexer->lookahead != '<') {
            return false;
        }
        lexer->advance(lexer, false);
    }
    return lexer->lookahead != '<' && scan_marker_end(state, lexer);
}

typedef struct {
    int32_t quote;
    bool has_text;
    // A heredoc marker is a word of its own, maybe with digits before it: the
    // shift of $((1<<3)) and the here-string of <<<foo are not markers.
    bool marker_allowed;
    // Whether the end of the token is marked after its last character.
    bool marked;
} shell_text;

static void mark_shell_text(TSLexer *lexer, shell_text *text) {
    if (text->has_text && !text->marked) {
        lexer->mark_end(lexer);
        text->marked = true;
    }
}

// Scan an escape character of a shell command, and the character it escapes.
// Return true if it is a line continuation, which ends the text.
static bool scan_shell_escape(TSLexer *lexer, shell_text *text) {
    mark_shell_text(lexer, text);
    text->marker_allowed = false;
    lexer->advance(lexer, false);
    if (is_directive_space(lexer->lookahead) || is_line_end(lexer)) {
        return consume_continuation_end(lexer);
    }
    if (text->quote != '\'') {
        lexer->advance(lexer, false);
    }
    return false;
}

// Scan an angle bracket of a shell command. Return true if it starts a heredoc
// marker. The lexer is then after its two angle brackets.
static bool scan_shell_angle(TSLexer *lexer, shell_text *text) {
    mark_shell_text(lexer, text);
    text->marker_allowed = false;
    lexer->advance(lexer, false);
    if (lexer->lookahead != '<') {
        return false;
    }
    lexer->advance(lexer, false);
    return lexer->lookahead != '<' && !is_line_end(lexer) &&
           !is_inline_space(lexer->lookahead);
}

static void scan_shell_character(TSLexer *lexer, shell_text *text) {
    int32_t current = lexer->lookahead;
    if (text->quote) {
        text->quote = current == text->quote ? 0 : text->quote;
    } else if (current == '"' || current == '\'') {
        text->quote = current;
    }
    text->marker_allowed =
        text->marker_allowed && current >= '0' && current <= '9';
    lexer->advance(lexer, false);
}

// Scan the text of a shell command, up to the end of the line, a line
// continuation or a heredoc marker. If there is no text before a heredoc
// marker, scan the marker. The caller may have scanned the start of the text.
static bool scan_shell_text(scanner_state *state, TSLexer *lexer, int symbol,
                            bool has_text) {
    shell_text text = {.quote = state->quote,
                       .has_text = has_text,
                       .marker_allowed = !has_text};

    lexer->result_symbol = symbol;
    for (;;) {
        if (is_line_end(lexer)) {
            text.quote = 0;
            break;
        }
        if (is_inline_space(lexer->lookahead)) {
            mark_shell_text(lexer, &text);
            lexer->advance(lexer, !text.has_text);
            text.marker_allowed = true;
            continue;
        }
        if (lexer->lookahead == state->escape_char) {
            if (scan_shell_escape(lexer, &text)) {
                break;
            }
        } else if (lexer->lookahead == '<' && text.marker_allowed &&
                   !text.quote) {
            if (scan_shell_angle(lexer, &text)) {
                if (text.has_text) {
                    break;
                }
                return scan_marker_end(state, lexer);
            }
        } else {
            scan_shell_character(lexer, &text);
        }
        text.has_text = true;
        text.marked = false;
    }

    if (!text.has_text) {
        return false;
    }
    mark_shell_text(lexer, &text);
    state->quote = text.quote;
    state->continued = false;
    return true;
}

// Read a word, and tell whether the grammar reads it as the start of
// something else than a shell command: the CMD or NONE of a HEALTHCHECK.
static bool scan_healthcheck_keyword(TSLexer *lexer) {
    char word[KEYWORD_CAPACITY];
    unsigned len = 0;
    while (is_ascii_alpha(lexer->lookahead) && len < KEYWORD_CAPACITY - 1) {
        word[len++] = serialize_char(lexer->lookahead);
        lexer->advance(lexer, false);
    }
    word[len] = '\0';
    if (!is_line_end(lexer) && !is_inline_space(lexer->lookahead)) {
        return false;
    }
    if (strcmp(word, "NONE") == 0) {
        return true;
    }
    return (len == 3 && to_lower_ascii((unsigned char)word[0]) == 'c' &&
            to_lower_ascii((unsigned char)word[1]) == 'm' &&
            to_lower_ascii((unsigned char)word[2]) == 'd') != 0;
}

// Scan the first token of a shell command.
static bool scan_shell_start(scanner_state *state, TSLexer *lexer,
                             int symbol) {
    if (lexer->lookahead == '[') {
        bool next_line = false;
        lexer->result_symbol = symbol;
        if (scan_array(state, lexer, &next_line)) {
            return false;
        }
        if (next_line) {
            state->continued = false;
            return true;
        }
        return scan_shell_text(state, lexer, symbol, true);
    }

    if (symbol != SHELL_START && lexer->lookahead == '-') {
        lexer->advance(lexer, false);
        if (lexer->lookahead == '-') {
            lexer->advance(lexer, false);
            if (lexer->lookahead >= 'a' && lexer->lookahead <= 'z') {
                return false;
            }
        }
        return scan_shell_text(state, lexer, symbol, true);
    }

    if (symbol == HEALTHCHECK_START && is_ascii_alpha(lexer->lookahead)) {
        return !scan_healthcheck_keyword(lexer) &&
               scan_shell_text(state, lexer, symbol, true);
    }

    return scan_shell_text(state, lexer, symbol, false);
}

// Match a `$` that does NOT begin a valid ${...} or $identifier expansion, so
// it is literal text (e.g. cost$, $5, $$, a trailing bare $). This needs one
// character of lookahead past the `$`, which a grammar regex token cannot do.
// A `$` followed by an identifier char or `{` is left for the grammar's
// expansion rules.
static bool scan_literal_dollar(TSLexer *lexer) {
    if (lexer->lookahead != '$') {
        return false;
    }

    lexer->advance(lexer, false);

    int32_t next = lexer->lookahead;
    bool starts_expansion =
        (next == '{' || next == '_' || is_ascii_alpha(next)) != 0;
    if (starts_expansion) {
        return false;
    }

    lexer->result_symbol = LITERAL_DOLLAR;
    return true;
}

// Scan the # or ## of an expansion. It sticks to the name of the variable, so
// it can't start a comment.
static bool scan_hash_operator(TSLexer *lexer, const bool *valid_symbols) {
    if (!valid_symbols[HASH_OPERATOR] || valid_symbols[ERROR_SENTINEL] ||
        lexer->lookahead != '#') {
        return false;
    }
    lexer->advance(lexer, false);
    if (lexer->lookahead == '#') {
        lexer->advance(lexer, false);
    }
    lexer->mark_end(lexer);
    lexer->result_symbol = HASH_OPERATOR;
    return true;
}

static bool is_continued_comment_line(TSLexer *lexer) {
    if (lexer->get_column(lexer) != 0) {
        return false;
    }

    skip_inline_whitespace(lexer);
    return lexer->lookahead == '#';
}

static bool scan_keyword_terminator(TSLexer *lexer,
                                    const bool *valid_symbols) {
    if (!valid_symbols[KEYWORD_TERMINATOR] ||
        valid_symbols[ERROR_SENTINEL]) {
        return false;
    }

    if (is_line_end(lexer)) {
        lexer->mark_end(lexer);
        lexer->result_symbol = KEYWORD_TERMINATOR;
        return true;
    }

    if (!is_inline_space(lexer->lookahead)) {
        return false;
    }

    lexer->mark_end(lexer);
    if (is_continued_comment_line(lexer)) {
        return false;
    }

    lexer->result_symbol = KEYWORD_TERMINATOR;
    return true;
}

// Scan the content of the current heredoc, or its end. The lexer is at the
// start of a line.
static bool scan_heredoc(scanner_state *state, TSLexer *lexer) {
    if (state->heredoc_count == 0) {
        state->in_heredoc = false;
        return false;
    }

    bool has_text = false;
    bool before_instruction = false;
    lexer->result_symbol = HEREDOC_TEXT;
    for (;;) {
        lexer->mark_end(lexer);
        if (lexer->eof(lexer)) {
            break;
        }

        bool stripped = false;
        while (state->stripping_heredoc && lexer->lookahead == '\t') {
            lexer->advance(lexer, !has_text);
            stripped = true;
        }
        // A delimiter always fits in the buffer. A longer line is not one.
        char line[DEL_SPACE];
        unsigned len = 0;
        while (!is_line_end(lexer)) {
            if (len < DEL_SPACE - 1) {
                line[len++] = serialize_char(lexer->lookahead);
            }
            lexer->advance(lexer, false);
        }
        line[len] = '\0';

        if (strcmp(line, state->heredocs[0] + 1) == 0) {
            if (!has_text) {
                lexer->mark_end(lexer);
                lexer->result_symbol = HEREDOC_END;
                pop_heredoc(state);
            }
            return true;
        }
        if (state->heredoc_unfinished && !stripped &&
            starts_with_keyword(line)) {
            before_instruction = true;
            break;
        }
        consume_line_end(lexer);
        has_text = true;
    }

    if (!has_text) {
        clear_heredocs(state);
        // The content took the line ending before the next instruction.
        state->newline_missing = before_instruction;
        state->indent = 0;
        lexer->result_symbol = HEREDOC_MISSING_END;
    }
    return true;
}

static bool scan_comment_newline(scanner_state *state, TSLexer *lexer,
                                 const bool *valid_symbols) {
    if (!state->after_comment) {
        return false;
    }
    state->after_comment = false;
    if (!valid_symbols[COMMENT_NEWLINE] || !consume_line_end(lexer)) {
        return false;
    }
    start_line(state, lexer);
    lexer->result_symbol = COMMENT_NEWLINE;
    return true;
}

// During error recovery, the parser can end the unfinished instruction at the
// line ending, or skip that line ending. When it skips it, it could take the
// next instructions as arguments, or drop them. Make that expensive, with a
// visible token per character, so that the parser prefers to end the
// instruction. Stop at the end of the line, so that a parser with no other
// choice only loses that line. Else, the line starts with an unknown keyword:
// skip it as a whole.
static bool must_skip(scanner_state *state, TSLexer *lexer) {
    return !state->continued &&
           (state->skipping || (is_ascii_alpha(lexer->lookahead) &&
                                is_first_of_line(state, lexer)));
}

static bool scan_skipped(scanner_state *state, TSLexer *lexer,
                         const bool *valid_symbols) {
    if (lexer->eof(lexer)) {
        return false;
    }
    if (!state->skipping) {
        consume_to_line_end(lexer);
        lexer->result_symbol = ERROR_SENTINEL;
    } else if (valid_symbols[NEWLINE] && is_line_end(lexer)) {
        state->skipping = false;
        return scan_newline(state, lexer, NEWLINE, false);
    } else {
        lexer->advance(lexer, false);
        lexer->result_symbol = SKIPPED_CHARACTER;
    }
    lexer->mark_end(lexer);
    return true;
}

// An instruction in upper case at the start of a line is a new instruction,
// even after a line continuation. Docker reads it as part of the previous
// instruction, but it is only there while the end of that instruction is being
// typed. In an open quote, it is more likely text. HEALTHCHECK can come before
// a CMD.
static bool may_start_instruction(scanner_state *state, TSLexer *lexer,
                                  const bool *valid_symbols) {
    return state->continued && !state->quote && state->indent == 0 &&
           valid_symbols[NEWLINE] && !valid_symbols[ERROR_SENTINEL] &&
           !valid_symbols[HEALTHCHECK_START] && lexer->lookahead >= 'A' &&
           lexer->lookahead <= 'Z' && lexer->get_column(lexer) == 0;
}

static bool scan_instruction_start(scanner_state *state, TSLexer *lexer,
                                   const bool *valid_symbols) {
    lexer->mark_end(lexer);
    if (scan_keyword(lexer, false)) {
        state->continued = false;
        clear_heredocs(state);
        lexer->result_symbol = NEWLINE;
        return true;
    }
    return valid_symbols[SHELL_TEXT] &&
           scan_shell_text(state, lexer, SHELL_TEXT, true);
}

// Return the symbol of the shell text that the parser accepts, or 0.
static int find_shell_symbol(const bool *valid_symbols) {
    if (!valid_symbols[ERROR_SENTINEL]) {
        for (int symbol = SHELL_TEXT; symbol >= SHELL_START; symbol--) {
            if (valid_symbols[symbol]) {
                return symbol;
            }
        }
    }
    return 0;
}

// Scan a line continuation, or a shell text that starts with an escape
// character.
static bool scan_escape(scanner_state *state, TSLexer *lexer, int shell_symbol,
                        const bool *valid_symbols) {
    lexer->advance(lexer, false);
    bool blank = is_directive_space(lexer->lookahead) || is_line_end(lexer);
    if (blank && consume_continuation_end(lexer)) {
        close_directive_prologue(state);
        state->continued = true;
        start_line(state, lexer);
        lexer->result_symbol = valid_symbols[REQUIRED_LINE_CONTINUATION]
                                   ? REQUIRED_LINE_CONTINUATION
                                   : LINE_CONTINUATION;
        return true;
    }
    if (!shell_symbol) {
        return false;
    }
    if (!blank && state->quote != '\'') {
        lexer->advance(lexer, false);
    }
    return scan_shell_text(state, lexer, shell_symbol, true);
}

static bool scan_shell(scanner_state *state, TSLexer *lexer, int symbol,
                       bool blank_before) {
    if (symbol == SHELL_TEXT) {
        return scan_shell_text(state, lexer, symbol, false);
    }
    // A command that follows a parameter starts after a blank: the comma of
    // --mount=type=cache,target=/foo belongs to the parameter.
    return (blank_before || is_first_of_line(state, lexer)) &&
           scan_shell_start(state, lexer, symbol);
}

static bool scan_line_ending(scanner_state *state, TSLexer *lexer,
                             const bool *valid_symbols) {
    // HEREDOC_NL only matches a linebreak if there are open heredocs. This is
    // necessary to avoid a conflict in the grammar since a normal line break
    // could either be the start of a heredoc or the end of an instruction.
    if (valid_symbols[HEREDOC_NL] && state->heredoc_count > 0) {
        return scan_newline(state, lexer, HEREDOC_NL, false);
    }

    // A line continuation can be missing before the instruction is complete.
    if ((valid_symbols[NEWLINE] || valid_symbols[MISSING_LINE_CONTINUATION]) &&
        scan_newline(state, lexer, NEWLINE, !valid_symbols[ERROR_SENTINEL])) {
        state->skipping = valid_symbols[ERROR_SENTINEL];
        return valid_symbols[NEWLINE] ||
               lexer->result_symbol == MISSING_LINE_CONTINUATION;
    }

    return valid_symbols[ERROR_SENTINEL] && scan_marker(state, lexer);
}

// Scan a token outside of the shell commands. The lexer is after the blanks.
static bool scan_token(scanner_state *state, TSLexer *lexer,
                       const bool *valid_symbols) {
    if (valid_symbols[LITERAL_DOLLAR] && scan_literal_dollar(lexer)) {
        return true;
    }

    if (valid_symbols[COMMENT] && scan_comment(state, lexer)) {
        return true;
    }

    if (valid_symbols[HEREDOC_MARKER] && scan_marker(state, lexer)) {
        return true;
    }

    return scan_line_ending(state, lexer, valid_symbols);
}

bool tree_sitter_containerfile_external_scanner_scan(void *payload, TSLexer *lexer,
                                                  const bool *valid_symbols) {
    scanner_state *state = payload;

    if (state->in_heredoc &&
        (valid_symbols[HEREDOC_TEXT] || valid_symbols[HEREDOC_END])) {
        return scan_heredoc(state, lexer);
    }

    if (state->newline_missing && valid_symbols[NEWLINE]) {
        state->newline_missing = false;
        lexer->mark_end(lexer);
        lexer->result_symbol = NEWLINE;
        return true;
    }

    if (scan_comment_newline(state, lexer, valid_symbols)) {
        return true;
    }

    if (!valid_symbols[ERROR_SENTINEL]) {
        state->skipping = false;
    } else if (must_skip(state, lexer)) {
        return scan_skipped(state, lexer, valid_symbols);
    }

    // A zero-width word boundary right after an instruction keyword: only
    // whitespace, a line end, or EOF may follow, so glued forms (FROMalpine)
    // fail to parse. Checked before scan_escape, since skipping the inline
    // whitespace would move the lexer off the boundary. When the
    // lookahead is the escape char, we fall through instead of failing so a
    // line continuation is consumed as an extra first and the boundary is
    // re-checked at the start of the continued line; this matches BuildKit's
    // join-then-tokenize semantics (`FROM\<nl> alpine` is valid, while
    // `FROM\<nl>alpine` joins to FROMalpine and is not). Suppressed during
    // error recovery (ERROR_SENTINEL valid): zero-width tokens there can
    // prevent the parser from making progress.
    if (scan_keyword_terminator(lexer, valid_symbols)) {
        return true;
    }

    if (scan_hash_operator(lexer, valid_symbols)) {
        return true;
    }

    if (may_start_instruction(state, lexer, valid_symbols)) {
        return scan_instruction_start(state, lexer, valid_symbols);
    }

    int shell_symbol = find_shell_symbol(valid_symbols);
    if (shell_symbol && shell_symbol != SHELL_TEXT) {
        state->quote = 0;
    }

    bool blank_before = is_inline_space(lexer->lookahead);
    skip_inline_whitespace(lexer);

    if (lexer->lookahead == state->escape_char &&
        (valid_symbols[LINE_CONTINUATION] ||
         valid_symbols[REQUIRED_LINE_CONTINUATION] || shell_symbol)) {
        return scan_escape(state, lexer, shell_symbol, valid_symbols);
    }

    // Docker only reads a # as a comment at the start of a line.
    if (shell_symbol && !is_line_end(lexer) &&
        !(lexer->lookahead == '#' && is_first_of_line(state, lexer))) {
        return scan_shell(state, lexer, shell_symbol, blank_before);
    }

    return scan_token(state, lexer, valid_symbols);
}
