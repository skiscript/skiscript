#ifndef SKI_TYPECHECK_H
#define SKI_TYPECHECK_H

#include <string>

struct ast;

namespace ski {
namespace typecheck {

enum class Mode {
    Off,
    Loose,
    Warn,
    Strict,
};

void set_mode(Mode mode);
Mode mode();
bool parse_mode(const char *text, Mode &mode);
const char *mode_name(Mode mode);

/* Check one top-level statement before evaluation.  Returns false when a
 * definite type error was reported; callers should skip evaluation. */
bool check_statement(struct ast *statement);

/*
 * Analysis-only two-phase checking.  In `ski lint` / `ski lsp` the source is
 * parsed statement by statement, so a function defined later is unknown when
 * an earlier body is checked.  After enabling deferral for one source,
 * `check_statement_deferred` takes ownership of that source's statements and
 * queues them instead of checking; `run_deferred_checks` checks them once the
 * whole file (and its imports) has been parsed, when every declaration is
 * registered.  Statements from other sources (imported packages) are checked
 * immediately and return false.
 */
void enable_deferred_checks(const std::string &source_name);
/* Returns true when the statement was queued and the caller must not free it. */
bool check_statement_deferred(struct ast *statement);
void run_deferred_checks();

/* Skip checking while this scope is alive.  Used for trusted sources that are
 * shipped with the interpreter (the embedded std packages); user code is still
 * checked normally. */
class suppress_scope {
  public:
    explicit suppress_scope(bool enabled = true);
    ~suppress_scope();

    suppress_scope(const suppress_scope &) = delete;
    suppress_scope &operator=(const suppress_scope &) = delete;

  private:
    bool active_;
    bool previous_;
};

/* Drop persistent checker state associated with a source name.  Used when a
 * file is analyzed repeatedly (lint runs, language-server document versions). */
void forget_source(const std::string &source_name);

} // namespace typecheck
} // namespace ski

#endif
