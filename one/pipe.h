/*
 * pipe.h: the entry of the new path. sema_emit_file calls pipe_emit_file before it looks at any older result.
 *
 *     OneMode      new path        if it refuses
 *     OFF          not run         older backends
 *     AUTO         run if open     error with all reasons; not open (`base` is closed): older backends
 *     ONLY         run             error with all reasons
 *     SHADOW       run, thrown away; reasons and times are reported; the older backends make the object
 */
#ifndef RAPIDC_ONE_PIPE_H
#define RAPIDC_ONE_PIPE_H

#include "one.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum OneMode { ONE_MODE_OFF = 0, ONE_MODE_AUTO, ONE_MODE_ONLY, ONE_MODE_SHADOW } OneMode;

typedef struct OneInput {
    const char *path;
    const char *text;
    size_t length;
} OneInput;

/* Parses, expands and declares all files of the module once, before the driver starts its workers: the steps are those
 * at the top of expand.h. The trees are our own; those of the older stages are not touched. NULL only if memory or an
 * image is missing (*why). A worker may call pipe_emit_file for several files; see the lifetimes in one.h. */
OneModule *pipe_open(const OneOptions *options, const OneInput *files, uint32_t file_count, const char **why);
void pipe_close(OneModule *m);
void pipe_prepare_partitions(OneModule *m);

/* WRONG: a data race, which the older path would not see. Such a file is refused whatever the mode is. */
typedef enum PipeResult { PIPE_WRITTEN = 0, PIPE_REFUSED, PIPE_IO_ERROR, PIPE_WRONG } PipeResult;

/* Safe to call in several processes at once, each with another file. On refusal nothing is left behind: the object is
 * complete in memory, the request queue empty and both checks of gate.h passed before the output file exists. */
PipeResult pipe_emit_file(OneModule *m, uint32_t file, const char *out_path, char *why, size_t why_size);

/* One line per refusal and file, tab separated: file number, stage, why, capability, line, column, place, text. No
 * names and no source text. `to` is appended to in one write per file. */
bool pipe_report_to(OneModule *m, const char *to);

/* For tests and tools: run up to a stage and print its result. "tt", "ir", "ir-raw", "abi", "symbols". */
bool pipe_dump(OneModule *m, uint32_t file, const char *what, OneText *out);

/* The object from textual IR or a textual typed tree, skipping everything before. */
PipeResult pipe_from_text(const OneOptions *options, const char *what, const char *text, const char *out_path,
                          char *why, size_t why_size);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_PIPE_H */
