// Fuzz-harness helper compiled into libogq: drop everything a parse left in the thread's memory contexts.
// raw_parser_opengauss_dolphin re-runs knl_thread_init + create_session_context on every call and never
// frees them (one-shot design), which costs ~MBs of RSS per input and would OOM the fuzzer.
#include "postgres.h"
#include "knl/knl_thread.h"
#include "utils/memutils.h"

extern "C" void og_query_release_state()
{
    MemoryContext top = t_thrd.top_mem_cxt;
    if (top == NULL) {
        return;
    }
    t_thrd.proc = NULL;
    CurrentMemoryContext = top;
    MemoryContextUnSeal(top);
    MemoryContextDeleteChildren(top, NULL);
    MemoryContextUnSeal(top);
    MemoryContextReset(top);
    u_sess = NULL;
    t_thrd.fake_session = NULL;
    t_thrd.mcxt_group = NULL;
    // Recreate the children MemoryContextInit() makes (it returns early once the top context exists).
    ErrorContext = AllocSetContextCreate(top, "ErrorContext", 8 * 1024, 8 * 1024, 8 * 1024);
    AlignMemoryContext = AllocSetContextCreate(top, "AlignContext", ALLOCSET_DEFAULT_MINSIZE,
        ALLOCSET_DEFAULT_INITSIZE, ALLOCSET_DEFAULT_MAXSIZE, MEMALIGN_CONTEXT);
    t_thrd.mem_cxt.profile_log_mem_cxt = AllocSetContextCreate(top, "Profile Logging", ALLOCSET_DEFAULT_MINSIZE,
        ALLOCSET_DEFAULT_INITSIZE, ALLOCSET_DEFAULT_MAXSIZE);
}

// Fuzz entry: the body of upstream's raw_parser_opengauss_dolphin() (src_mock.cpp: raw_parser_opengauss +
// the create_json_walker loop), with one difference in the error path. Upstream's PG_CATCH does
// MemoryContextSwitchTo(CurrentMemoryContext), a no-op: ereport() left CurrentMemoryContext at ErrorContext,
// so CopyErrorData() trips Assert(CurrentMemoryContext != ErrorContext) on every syntax error once
// assert_enabled is on (and copies the error into the context FlushErrorState() then resets). This driver
// restores the context saved before PG_TRY, as backend code does, so the parser's own Asserts can stay on.
#include "nodes/pg_list.h"
#include "parser/parser.h"
#include "storage/proc.h"
#include "cjson/cJSON.h"

#ifdef DOLPHIN
extern "C" List* dolphin_raw_parser(const char* str, List** query_string_locationlist);
#endif
extern bool create_json_walker(Node* node, void* walker_context);

// Same layout as src_mock.cpp's json_walker_context (file-local there).
typedef struct og_json_walker_context {
    cJSON* root_obj;
    cJSON* cur_obj;
    cJSON* pre_obj;
    Node* parent_node;
} og_json_walker_context;

extern "C" bool og_query_parse_checked(const char* str)
{
    MemoryContextInit();
    knl_thread_init(WORKER);
    t_thrd.fake_session = create_session_context(t_thrd.top_mem_cxt, 0);
    t_thrd.fake_session->status = KNL_SESS_FAKE;
    u_sess = t_thrd.fake_session;
    struct PGPROC proc;
    t_thrd.proc = &proc;
    proc.workingVersionNum = 0;

    List* volatile parsetree_list = NULL;
    volatile bool ok = true;
    MemoryContext oldcxt = CurrentMemoryContext;
    PG_TRY();
    {
#ifdef DOLPHIN
        parsetree_list = dolphin_raw_parser(str, NULL);
#else
        parsetree_list = raw_parser(str, NULL);
#endif
    }
    PG_CATCH();
    {
        (void)MemoryContextSwitchTo(oldcxt);
        (void)CopyErrorData();  // freed with the thread's contexts by og_query_release_state()
        FlushErrorState();
        ok = false;
    }
    PG_END_TRY();

    if (ok && parsetree_list != NULL) {
        og_json_walker_context jc = {cJSON_CreateObject(), NULL, NULL, NULL};
        cJSON_AddArrayToObject(jc.root_obj, "stmts");
        ListCell* cell = NULL;
        foreach (cell, parsetree_list) {
            jc.cur_obj = jc.root_obj;
            jc.parent_node = NULL;
            create_json_walker((Node*)lfirst(cell), &jc);
        }
        char* s = cJSON_Print(jc.root_obj);
        free(s);
        cJSON_Delete(jc.root_obj);
    }
    t_thrd.proc = NULL;
    return ok;
}
