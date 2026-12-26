/// <reference types="tree-sitter-cli/dsl"/>
// @ts-check

/**
 * @param {RuleOrLiteral} atom
 * @param {RuleOrLiteral} continuation
 * @returns {RuleOrLiteral}
 */
const spacedValue = (atom, continuation) =>
  seq(repeat1(atom), repeat(continuation));

/**
 * @param {RuleOrLiteral} continuation
 * @returns {RuleOrLiteral}
 */
const continuedSpacedValue = (continuation) =>
  seq(continuation, repeat(continuation));

/**
 * An instruction keyword (case-insensitive regex) followed by the external
 * scanner's zero-width word-boundary token, which succeeds only when the
 * keyword is followed by whitespace, a line end, or EOF. This rejects glued
 * forms like `FROMalpine` or `RUNecho`, which regex tokens alone cannot do
 * (tree-sitter regexes have no lookahead, and `word:`-based keyword
 * extraction only applies to string-literal keywords).
 *
 * @param {GrammarSymbols<string>} $
 * @param {RegExp} pattern
 * @param {string} name
 * @returns {RuleOrLiteral}
 */
const keyword = ($, pattern, name) =>
  seq(alias(pattern, name), $._keyword_terminator);

/**
 * @param {GrammarSymbols<string>} $
 * @param {RuleOrLiteral} atom
 * @returns {RuleOrLiteral}
 */
const spacedValueContinuation = ($, atom) =>
  seq(
    alias($.required_line_continuation, $.line_continuation),
    repeat1(atom),
  );

/**
 * @param {GrammarSymbols<string>} $
 * @param {RuleOrLiteral} start
 * @returns {RuleOrLiteral}
 */
const shellCommand = ($, start) =>
  seq(
    choice(start, $.heredoc_marker),
    repeat(choice($._shell_text, $.heredoc_marker)),
  );

/**
 * The inner content of a double-quoted string, shared by the standalone rule
 * and the immediate variant used for adjacent-segment concatenation.
 *
 * @param {GrammarSymbols<string>} $
 * @returns {RuleOrLiteral}
 */
const doubleQuotedBody = ($) =>
  repeat(
    choice(
      token.immediate(/[^"\n\\`\$]+/),
      alias($.double_quoted_escape_sequence, $.escape_sequence),
      token.immediate(/\$\(/),
      '\\',
      '`',
      $._immediate_expansion,
      // A `$` not starting a valid expansion is literal inside double quotes
      // too (e.g. "$5", "cost$"); handled by the external scanner's lookahead.
      $._literal_dollar,
    ),
  );

/**
 * The inner content of a single-quoted string (fully literal).
 *
 * @returns {RuleOrLiteral}
 */
const singleQuotedBody = () =>
  repeat(
    choice(
      token.immediate(/[^'\n\\`]+/),
      token.immediate(/[\\`]/),
    ),
  );

/**
 * A `KEY=` value made of one or more directly-adjacent segments that
 * concatenate, mirroring shell word parsing (K=pre"mid"post -> premidpost).
 * The first segment may lead with a quoted string (optionally trailed by an
 * unquoted run) or a bare unquoted run; each subsequent quoted segment must
 * abut the previous one and may itself be trailed by an unquoted run.
 *
 * @param {GrammarSymbols<string>} $
 * @param {RuleOrLiteral} leadingQuoted
 * @returns {RuleOrLiteral}
 */
const adjacentValue = ($, leadingQuoted) =>
  seq(
    choice(
      seq(leadingQuoted, optional($.unquoted_string)),
      $.unquoted_string,
    ),
    repeat(
      seq(
        choice(
          alias($._immediate_double_quoted_string, $.double_quoted_string),
          alias($._immediate_single_quoted_string, $.single_quoted_string),
        ),
        optional($.unquoted_string),
      ),
    ),
  );

export default grammar({
  name: 'containerfile',

  extras: ($) => [
    /[ \t\r\f]+/,
    $.line_continuation,
    // The end of a line that lacks its line continuation, while the next line
    // clearly goes on with the same instruction. This is an error for Docker,
    // but it happens each time a line is typed inside an instruction. Without
    // this node, the rest of the instruction would be an error.
    $.missing_line_continuation,
    $.comment,
    $._comment_newline,
  ],
  externals: ($) => [
    $.comment,
    $._comment_newline,
    $.line_continuation,
    $.required_line_continuation,
    $.missing_line_continuation,
    $._newline,
    $._shell_start,
    $._run_start,
    $._healthcheck_start,
    $._shell_text,
    $.heredoc_marker,
    $._heredoc_text,
    $.heredoc_end,
    $._heredoc_missing_end,
    $._heredoc_nl,
    $._literal_dollar,
    $._hash_operator,
    $._keyword_terminator,
    // These two are never valid. The scanner uses them during error recovery.
    $.skipped_character,
    $._error_sentinel,
  ],

  rules: {
    source_file: ($) =>
      seq(
        repeat($._newline),
        optional(
          seq(
            $._instruction,
            repeat(seq(repeat1($._newline), $._instruction)),
            repeat($._newline),
          ),
        ),
      ),

    _instruction: ($) =>
      choice(
        $.from_instruction,
        $.run_instruction,
        $.cmd_instruction,
        $.label_instruction,
        $.expose_instruction,
        $.env_instruction,
        $.add_instruction,
        $.copy_instruction,
        $.entrypoint_instruction,
        $.volume_instruction,
        $.user_instruction,
        $.workdir_instruction,
        $.arg_instruction,
        $.onbuild_instruction,
        $.stopsignal_instruction,
        $.healthcheck_instruction,
        $.shell_instruction,
        $.maintainer_instruction,
        $.cross_build_instruction,
      ),

    from_instruction: ($) =>
      seq(
        keyword($, /[fF][rR][oO][mM]/, 'FROM'),
        optional($.param),
        $.image_spec,
        optional(seq(keyword($, /[aA][sS]/, 'AS'), field('as', $.image_alias))),
      ),

    run_instruction: ($) =>
      seq(
        keyword($, /[rR][uU][nN]/, 'RUN'),
        repeat(
          choice(
            $.param,
            $.mount_param,
          ),
        ),
        choice($.json_string_array, alias($._run_command, $.shell_command)),
        repeat($.heredoc_block),
      ),

    cmd_instruction: ($) =>
      seq(
        keyword($, /[cC][mM][dD]/, 'CMD'),
        choice($.json_string_array, $.shell_command),
      ),

    label_instruction: ($) =>
      seq(
        keyword($, /[lL][aA][bB][eE][lL]/, 'LABEL'),
        choice(repeat1($.label_pair), alias($._spaced_label_pair, $.label_pair)),
      ),

    expose_instruction: ($) =>
      seq(
        keyword($, /[eE][xX][pP][oO][sS][eE]/, 'EXPOSE'),
        repeat1($.expose_port),
      ),

    env_instruction: ($) =>
      seq(
        keyword($, /[eE][nN][vV]/, 'ENV'),
        choice(repeat1($.env_pair), alias($._spaced_env_pair, $.env_pair)),
      ),

    add_instruction: ($) =>
      seq(
        keyword($, /[aA][dD][dD]/, 'ADD'),
        repeat($.param),
        choice(
          $.json_string_array,
          // After a bare `--` end-of-options separator, source paths may
          // begin with `-`.
          seq(
            $.end_of_options,
            repeat1(
              seq(alias($.path_with_heredoc_or_dash, $.path), $._non_newline_whitespace),
            ),
            alias($.path_with_heredoc_or_dash, $.path),
            repeat($.heredoc_block),
          ),
          seq(
            repeat1(
              seq(alias($.path_with_heredoc, $.path), $._non_newline_whitespace),
            ),
            alias($.path_with_heredoc, $.path),
            repeat($.heredoc_block),
          ),
        ),
      ),

    copy_instruction: ($) =>
      seq(
        keyword($, /[cC][oO][pP][yY]/, 'COPY'),
        repeat($.param),
        choice(
          $.json_string_array,
          seq(
            $.end_of_options,
            repeat1(
              seq(alias($.path_with_heredoc_or_dash, $.path), $._non_newline_whitespace),
            ),
            alias($.path_with_heredoc_or_dash, $.path),
            repeat($.heredoc_block),
          ),
          seq(
            repeat1(
              seq(alias($.path_with_heredoc, $.path), $._non_newline_whitespace),
            ),
            alias($.path_with_heredoc, $.path),
            repeat($.heredoc_block),
          ),
        ),
      ),

    entrypoint_instruction: ($) =>
      seq(
        keyword($, /[eE][nN][tT][rR][yY][pP][oO][iI][nN][tT]/, 'ENTRYPOINT'),
        choice($.json_string_array, $.shell_command),
      ),

    volume_instruction: ($) =>
      seq(
        keyword($, /[vV][oO][lL][uU][mM][eE]/, 'VOLUME'),
        choice(
          $.json_string_array,
          seq($.path, repeat(seq($._non_newline_whitespace, $.path))),
        ),
      ),

    user_instruction: ($) =>
      seq(
        keyword($, /[uU][sS][eE][rR]/, 'USER'),
        field('user', choice(
          alias($._user_name_or_group, $.unquoted_string),
          $.double_quoted_string,
          $.single_quoted_string,
        )),
        optional(
          seq(
            token.immediate(':'),
            field('group', choice(
              alias($._immediate_user_name_or_group, $.unquoted_string),
              alias($._immediate_double_quoted_string, $.double_quoted_string),
              alias($._immediate_single_quoted_string, $.single_quoted_string),
            )),
          ),
        ),
      ),

    _user_name_or_group: ($) =>
      seq(
        choice(/([a-zA-Z_][-A-Za-z0-9_.]*|[0-9]+)/, $.expansion),
        repeat($._immediate_user_name_or_group_fragment),
      ),

    // same as _user_name_or_group but sticks to previous token
    _immediate_user_name_or_group: ($) =>
      repeat1($._immediate_user_name_or_group_fragment),

    _immediate_user_name_or_group_fragment: ($) =>
      choice(
        token.immediate(/([a-zA-Z_][-a-zA-Z0-9_.]*|[0-9]+)/),
        $._immediate_expansion,
      ),

    workdir_instruction: ($) =>
      seq(keyword($, /[wW][oO][rR][kK][dD][iI][rR]/, 'WORKDIR'), $.path),

    arg_instruction: ($) =>
      seq(
        keyword($, /[aA][rR][gG]/, 'ARG'),
        repeat1(
          seq(
            $._non_newline_whitespace,
            $.arg_pair,
          ),
        ),
      ),

    arg_pair: ($) =>
      seq(
        field('name', alias(/[a-zA-Z0-9_]+/, $.unquoted_string)),
        optional(
          seq(
            token.immediate('='),
            // The default is optional so an empty default (ARG X=) parses.
            optional(
              field('default',
                adjacentValue(
                  $,
                  choice(
                    $.double_quoted_string,
                    $.single_quoted_string,
                  ),
                )),
            ),
          ),
        ),
      ),

    onbuild_instruction: ($) =>
      seq(keyword($, /[oO][nN][bB][uU][iI][lL][dD]/, 'ONBUILD'), $._instruction),

    stopsignal_instruction: ($) =>
      seq(
        keyword($, /[sS][tT][oO][pP][sS][iI][gG][nN][aA][lL]/, 'STOPSIGNAL'),
        $._stopsignal_value,
      ),

    _stopsignal_value: ($) =>
      choice(
        $.double_quoted_string,
        seq(
          choice(/[A-Z0-9+-]+/, $.expansion),
          repeat(choice(token.immediate(/[A-Z0-9+-]+/), $._immediate_expansion)),
        ),
      ),

    healthcheck_instruction: ($) =>
      seq(
        keyword($, /[hH][eE][aA][lL][tT][hH][cC][hH][eE][cC][kK]/, 'HEALTHCHECK'),
        optional(
          choice(
            'NONE',
            seq(
              repeat($.param),
              choice(
                alias($._healthcheck_cmd_instruction, $.cmd_instruction),
                alias($._healthcheck_command, $.shell_command),
              ),
            ),
          ),
        ),
      ),

    _healthcheck_cmd_instruction: ($) =>
      seq(
        keyword($, /[cC][mM][dD]/, 'CMD'),
        optional(choice($.json_string_array, $.shell_command)),
      ),

    shell_instruction: ($) =>
      seq(keyword($, /[sS][hH][eE][lL][lL]/, 'SHELL'), $.json_string_array),

    maintainer_instruction: ($) =>
      seq(
        keyword($, /[mM][aA][iI][nN][tT][aA][iI][nN][eE][rR]/, 'MAINTAINER'),
        /.*/,
      ),

    cross_build_instruction: ($) =>
      seq(
        keyword(
          $,
          /[cC][rR][oO][sS][sS]_[bB][uU][iI][lL][dD][a-zA-Z_]*/,
          'CROSS_BUILD',
        ),
        /.*/,
      ),

    heredoc_block: ($) =>
      seq(
        // A heredoc block starts with a line break after the instruction it
        // belongs to. The herdoc_nl token is a special token that only matches
        // \n if there's at least one open heredoc to avoid conflicts.
        // We also alias this token to hide it from the output like all other
        // whitespace.
        $._heredoc_nl,
        // The body (everything before the closing delimiter) is wrapped in a
        // named node so language injection can target exactly the redirected
        // content, excluding the heredoc_end delimiter line.
        optional($.heredoc_content),
        // An unfinished heredoc ends before the next instruction.
        choice($.heredoc_end, $._heredoc_missing_end),
      ),

    heredoc_content: ($) =>
      $._heredoc_text,

    path: ($) =>
      seq(
        choice(
          /[^-\s\$<]/, // cannot start with a '-' to avoid conflicts with params
          /<[^<]/, // cannot start with a '<<' to avoid conflicts with heredocs (a single < is fine, though)
          $.expansion,
        ),
        repeat(choice(token.immediate(/[^\s\$]+/), $._immediate_expansion)),
      ),

    path_with_heredoc: ($) =>
      choice(
        $.heredoc_marker,
        seq(
          choice(
            /[^-\s\$<]/, // cannot start with a '-' to avoid conflicts with params
            /<[^-\s\$<]/,
            $.expansion,
          ),
          repeat(choice(token.immediate(/[^\s\$]+/), $._immediate_expansion)),
        ),
      ),

    // Same as path_with_heredoc but the leading `-` restriction is lifted:
    // used only after an end_of_options `--`, where a source path may begin
    // with a dash (COPY -- -src /dst).
    path_with_heredoc_or_dash: ($) =>
      choice(
        $.heredoc_marker,
        seq(
          choice(
            /[^\s\$<]/,
            /<[^<]/,
            $.expansion,
          ),
          repeat(choice(token.immediate(/[^\s\$]+/), $._immediate_expansion)),
        ),
      ),

    expansion: $ =>
      seq('$', $._expansion_body),

    // we have 2 rules b/c aliases don't work as expected on seq() directly
    _immediate_expansion: $ => alias($._imm_expansion, $.expansion),
    _imm_expansion: $ =>
      seq(token.immediate('$'), $._expansion_body),

    _expansion_body: $ =>
      choice(
        $.variable,
        seq(
          token.immediate('{'),
          alias(token.immediate(/[a-zA-Z_][a-zA-Z0-9_]*/), $.variable),
          optional($.expansion_modifier),
          token.immediate('}'),
        ),
      ),

    // Shell-style parameter expansion modifier inside ${...}: a default/
    // alternate/error operator (:- - :+ + :? ?) or a pattern operator
    // (# ## % %% / //), followed by a word that may itself contain nested
    // expansions. The word runs to the matching brace.
    expansion_modifier: $ =>
      seq(
        $.expansion_operator,
        repeat(
          choice(
            // Exclude quote chars from the literal run so a quoted word
            // (e.g. ${var:-"blue}"}) is parsed as a string and its `}`/`$`
            // do not terminate the expansion prematurely.
            token.immediate(/[^}$"']+/),
            alias($._immediate_double_quoted_string, $.double_quoted_string),
            alias($._immediate_single_quoted_string, $.single_quoted_string),
            $._immediate_expansion,
            // A `$` not starting a valid expansion is literal inside a modifier
            // word too (e.g. ${foo:-$5}, ${foo:-cost$)); handled by the scanner.
            $._literal_dollar,
          ),
        ),
      ),

    // A real (non-alias) rule so the node is a public `sym_` symbol that older
    // tree-sitter query compilers (e.g. go-tree-sitter) accept in queries; an
    // alias of an inline token compiles to an unqueryable `aux_sym`.
    expansion_operator: ($) =>
      choice(token.immediate(/:?[-+?]|%%?|\/\/?/), $._hash_operator),

    variable: () => token.immediate(/[a-zA-Z_][a-zA-Z0-9_]*/),

    env_pair: ($) =>
      seq(
        field('name', $._env_key),
        token.immediate('='),
        optional(
          field('value', $._env_assignment_value),
        ),
      ),

    // A value is one or more directly-adjacent segments (quoted or unquoted)
    // that concatenate, mirroring shell word parsing (ENV K=pre"mid"post ->
    // premidpost). A quoted segment is the boundary between unquoted runs; an
    // unquoted run immediately after a closing quote abuts it. unquoted_string
    // is itself greedy, so it only ever appears once between quoted segments.
    _env_assignment_value: ($) =>
      adjacentValue(
        $,
        choice(
          $.double_quoted_string,
          $._env_single_quoted_string_with_trailing_quote,
        ),
      ),

    _env_single_quoted_string_with_trailing_quote: ($) =>
      seq($.single_quoted_string, optional($._env_trailing_single_quotes)),

    _env_trailing_single_quotes: () => token.immediate(/'+/),

    _spaced_env_pair: ($) =>
      seq(
        field('name', $._env_key),
        choice(
          seq(
            token.immediate(/[ \t]+/),
            field('value',
              choice(
                $.double_quoted_string,
                $.single_quoted_string,
                alias($._spaced_env_value, $.unquoted_string),
              )),
          ),
          field('value', alias($._continued_spaced_env_value, $.unquoted_string)),
        ),
      ),

    _env_key: ($) =>
      alias(/[a-zA-Z_][a-zA-Z0-9_]*/, $.unquoted_string),

    expose_port: ($) =>
      seq(
        choice(/\d+(-\d+)?/, $.expansion),
        // Protocol is optional and case-insensitive; Docker accepts only tcp,
        // udp, and sctp (and rejects anything else). It must abut the port.
        optional(choice(
          token.immediate(/\/([tT][cC][pP]|[uU][dD][pP]|[sS][cC][tT][pP])/),
          // The low precedence keeps this token out of the error recovery.
          seq(token.immediate(prec(-1, '/')), $._immediate_expansion),
        )),
      ),

    label_pair: ($) =>
      seq(
        field('key', $._label_key),
        token.immediate('='),
        field('value',
          adjacentValue(
            $,
            choice(
              $.double_quoted_string,
              $.single_quoted_string,
            ),
          )),
      ),

    _spaced_label_pair: ($) =>
      seq(
        field('key', $._label_key),
        // Legacy LABEL treats the first word as the key and the rest of the
        // line as the value, so quotes remain literal value text.
        choice(
          seq(
            token.immediate(/[ \t]+/),
            field('value', alias($._spaced_label_value, $.unquoted_string)),
          ),
          field('value', alias($._continued_spaced_label_value, $.unquoted_string)),
        ),
      ),

    _label_key: ($) =>
      choice(
        alias(/[-a-zA-Z0-9\._]+/, $.unquoted_string),
        $.double_quoted_string,
        $.single_quoted_string,
      ),

    image_spec: ($) =>
      seq(
        field('name', $.image_name),
        field('tag', optional($.image_tag)),
        field('digest', optional($.image_digest)),
      ),

    image_name: ($) =>
      seq(
        choice(/[^@:\s\$-]/, $.expansion),
        repeat(
          choice(
            token.immediate(/[^@:\s\$]+/),
            // A registry host may include a port: the `:PORT/` before the
            // repository path is part of the name, not the tag (which is the
            // colon after the final path segment). The port may be literal
            // digits or a build-arg expansion (registry:${PORT}/img). Matched
            // as a single token so it does not conflict with image_tag's `:`.
            token.immediate(/:(\d+|\$[a-zA-Z_][a-zA-Z0-9_]*|\$\{[^}]+\})\//),
            $._immediate_expansion,
          ),
        ),
      ),

    image_tag: ($) =>
      seq(
        token.immediate(':'),
        repeat1(choice(token.immediate(/[^@\s\$]+/), $._immediate_expansion)),
      ),

    image_digest: ($) =>
      seq(
        token.immediate('@'),
        repeat1(choice(token.immediate(/[a-zA-Z0-9:]+/), $._immediate_expansion)),
      ),

    // Generic parsing of options passed right after an instruction name.
    // The value surfaces $-expansions (e.g. --platform=$BUILDPLATFORM,
    // --chown=$USER:$GROUP) as expansion nodes so they can be highlighted.
    param: ($) =>
      seq(
        '--',
        field('name', token.immediate(/[a-z][-a-z]*/)),
        optional(
          seq(
            token.immediate('='),
            field('value', $._param_value),
          ),
        ),
      ),

    _param_value: ($) =>
      repeat1(
        choice(
          token.immediate(/[^\s\$]+/),
          $._immediate_expansion,
          // A `$` not starting a valid expansion is literal text
          // (--exclude=$5, a value ending in `$`); handled by the external
          // scanner's lookahead. A real $ident / ${...} is left to the grammar.
          $._literal_dollar,
        ),
      ),

    // POSIX end-of-options separator (`COPY -- src dst`). BuildKit stops flag
    // collection here; it's the documented way to pass a source path that
    // begins with `-`. A bare `--` not followed by a flag name.
    end_of_options: () => '--',

    // Specific parsing of the --mount option e.g.
    //
    //   --mount=type=cache,target=/root/.cache/go-build
    //
    mount_param: ($) => seq(
      '--',
      field('name', token.immediate('mount')),
      token.immediate('='),
      field(
        'value',
        seq(
          $.mount_param_param,
          repeat(
            seq(token.immediate(','), $.mount_param_param),
          ),
        ),
      ),
    ),

    mount_param_param: () => seq(
      token.immediate(/[^\s=,]+/),
      optional(seq(
        token.immediate('='),
        // The value is captured as a single literal run. (Unlike generic
        // --flag values, mount option values do not surface $-expansions as
        // nodes: the comma-separated mount grammar makes interleaving literal
        // text with expansions ambiguous, so we keep the whole value literal
        // to guarantee complete, non-truncating capture.)
        token.immediate(/[^\s,]+/),
      )),
    ),

    image_alias: ($) => seq(
      choice(/[-a-zA-Z0-9_.]+/, $.expansion),
      repeat(choice(token.immediate(/[-a-zA-Z0-9_.]+/), $._immediate_expansion)),
    ),

    // The external scanner reads the shell text, up to the end of the line, a
    // line continuation or a heredoc marker. The first token of a command
    // depends on the instruction: RUN and HEALTHCHECK can start with
    // parameters, and HEALTHCHECK with CMD or NONE.
    shell_command: ($) => shellCommand($, $._shell_start),
    _run_command: ($) => shellCommand($, $._run_start),
    _healthcheck_command: ($) => shellCommand($, $._healthcheck_start),

    json_string_array: ($) =>
      seq(
        '[',
        optional(
          seq($.json_string, repeat(seq(',', $.json_string))),
        ),
        ']',
      ),

    // Note that JSON strings are different from the other double-quoted
    // strings. They don't support $-expansions.
    // Convenient reference: https://www.json.org/
    json_string: ($) => seq(
      '"',
      repeat(
        choice(
          token.immediate(/[^"\\`\n]+/),
          alias($.json_escape_sequence, $.escape_sequence),
          token.immediate('`'),
        ),
      ),
      '"',
    ),

    json_escape_sequence: () => token.immediate(
      /\\(?:["\\/bfnrt]|u[0-9A-Fa-f]{4})/,
    ),

    double_quoted_string: ($) =>
      seq('"', doubleQuotedBody($), '"'),

    // Same as double_quoted_string but the opening quote must abut the
    // preceding token, so it can concatenate onto an adjacent value segment.
    _immediate_double_quoted_string: ($) =>
      seq(token.immediate('"'), doubleQuotedBody($), '"'),

    // Single-quoted strings are fully literal in Dockerfile shell parsing:
    // there is no escape processing (a backslash or backtick before the
    // closing quote does NOT escape it) and no $-expansions. A backslash/
    // backtick before a newline is still a line continuation (BuildKit joins
    // physical lines before quote processing), which is handled by the
    // external line_continuation extra; an isolated backslash/backtick is
    // literal text.
    single_quoted_string: () =>
      seq('\'', singleQuotedBody(), '\''),

    _immediate_single_quoted_string: () =>
      seq(token.immediate('\''), singleQuotedBody(), '\''),

    unquoted_string: ($) =>
      repeat1(
        choice(
          token.immediate(/[^\s\n\"'\\`\$]+/),
          token.immediate(/[\\`] /),
          token.immediate(/[\\`][^\s\n]/),
          $._immediate_expansion,
          // A `$` not starting a valid expansion is literal text. The external
          // scanner emits _literal_dollar for a `$` that is NOT followed by an
          // identifier char or `{` — the lookahead a regex token cannot do —
          // covering $5, $$, cost:$5.00, a trailing `cost$`, and a bare `$`,
          // while a real $ident / ${...} expansion is left to the grammar.
          $._literal_dollar,
        ),
      ),

    _spaced_label_value: ($) =>
      spacedValue(
        $._spaced_label_value_atom,
        $._spaced_label_value_continuation,
      ),

    _continued_spaced_label_value: ($) =>
      continuedSpacedValue(
        $._spaced_label_value_continuation,
      ),

    _spaced_label_value_continuation: ($) =>
      spacedValueContinuation(
        $,
        $._spaced_label_value_atom,
      ),

    _spaced_label_value_atom: ($) =>
      choice($._spaced_label_value_fragment, $._non_newline_whitespace),

    _spaced_label_value_fragment: ($) =>
      choice(
        token.immediate(/[^\s\n\\`\$]+/),
        token.immediate(/[\\`] /),
        token.immediate(/[\\`][^\s\n]/),
        $._immediate_expansion,
      ),

    // The legacy `ENV KEY value` value must not START with a quote (a leading
    // quote is parsed as a proper quoted string by _spaced_env_pair), so the
    // first fragment excludes quotes. Later atoms keep quotes as literal text
    // so a mid-line quote (ENV GREETING hello "world") does not error.
    _spaced_env_value: ($) =>
      seq(
        $._spaced_env_value_first_fragment,
        repeat($._spaced_env_value_atom),
        repeat($._spaced_env_value_continuation),
      ),

    _continued_spaced_env_value: ($) =>
      continuedSpacedValue(
        $._spaced_env_value_continuation,
      ),

    _spaced_env_value_continuation: ($) =>
      spacedValueContinuation(
        $,
        $._spaced_env_value_atom,
      ),

    _spaced_env_value_atom: ($) =>
      choice($._spaced_env_value_fragment, $._non_newline_whitespace),

    // First fragment of a spaced value: excludes a leading quote.
    _spaced_env_value_first_fragment: ($) =>
      choice(
        token.immediate(/[^\s\n\"'\\`\$]+/),
        token.immediate(/[\\`] /),
        token.immediate(/[\\`][^\s\n]/),
        $._immediate_expansion,
      ),

    // Legacy `ENV KEY value` takes the rest of the line as the value, with
    // quotes kept as literal text (matching _spaced_label_value_fragment).
    _spaced_env_value_fragment: ($) =>
      choice(
        token.immediate(/[^\s\n\\`\$]+/),
        token.immediate(/[\\`] /),
        token.immediate(/[\\`][^\s\n]/),
        $._immediate_expansion,
      ),

    // The active escape char (\ by default, or ` via `# escape=`) escapes
    // ", \, `, and $ inside double-quoted strings. A \$ is literal text (the
    // following identifier is NOT expanded).
    double_quoted_escape_sequence: () => token.immediate(
      /[\\`][\\`"]/,
    ),

    _non_newline_whitespace: () => token.immediate(/[\t ]+/),
  },
});
