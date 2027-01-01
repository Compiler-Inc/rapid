/*
 * mx_options.h: what the command line says about the programs and libraries that expand macros. mx_host.c reads it.
 */
#ifndef RAPIDC_ONE_MX_OPTIONS_H
#define RAPIDC_ONE_MX_OPTIONS_H

typedef enum OnePluginKind {
    ONE_PLUGIN_EXECUTABLE = 0,         /* -load-plugin-executable <program>#<module>,<module> */
    ONE_PLUGIN_LIBRARY,                /* -load-plugin-library <library> */
    ONE_PLUGIN_RESOLVED,               /* -load-resolved-plugin <library>#<program>#<module>,<module> */
    ONE_PLUGIN_PATH,                   /* -plugin-path <folder of libraries> */
    ONE_PLUGIN_EXTERNAL_PATH           /* -external-plugin-path <folder>#<program> */
} OnePluginKind;

typedef struct OnePlugin {
    OnePluginKind kind;
    const char *text;                  /* as it was written behind the option */
} OnePlugin;

#endif /* RAPIDC_ONE_MX_OPTIONS_H */
