#ifndef DUNLIN_COMMAND_LANGUAGE_H
#define DUNLIN_COMMAND_LANGUAGE_H

#include "../../catalogs/languages/command.inc"

/* 原文还用于机器诊断和旧版输出；只有展示给人的部分才查表。 */
#ifdef DUNLIN_CLI_LANGUAGES
#include "dunlin/desktop_language.h"
const char *cli_language_message(const char *source);
const char *cli_language_code(void);
#ifdef DUNLIN_CLI_DESKTOP_SDK
int cli_identity_language_index(const char *saved);
#endif
#define CLI_UI(id) cli_language_message(CLI_ORIGINAL_##id)
#define CLI_DIAGNOSTIC(text) cli_language_message(text)
#else
#define CLI_UI(id) CLI_ORIGINAL_##id
#define CLI_DIAGNOSTIC(text) (text)
#endif
#endif
