/* lang.h -- UI string table (English / Simplified Chinese)
 *
 * The table is one array of C strings per language.  lang_zh.c is compiled
 * with "-fexec-charset=GBK" so the Chinese text lands as GBK bytes, which is
 * what the ANSI window manager expects on a Chinese Windows 9x/2000..
 */
#ifndef Z7X_UI_LANG_H
#define Z7X_UI_LANG_H

enum {
  S_APPNAME, S_APPTITLE, S_FONT_FACE,
  /* menu bar */
  S_M_FILE, S_M_EDIT, S_M_VIEW, S_M_BOOKMARK, S_M_TOOLS, S_M_HELP,
  /* file menu */
  S_OPEN, S_CLOSE, S_EXIT,
  /* edit menu */
  S_SELALL, S_SELNONE, S_SELINV, S_DELETE, S_PASSWORD, S_INFO,
  /* view menu */
  S_REFRESH, S_SORTNAME, S_SORTSIZE, S_SORTTIME,
  /* bookmarks */
  S_BM_ADD, S_BM_CLEAR, S_BM_EMPTY,
  /* tools / help */
  S_OPTIONS, S_ABOUT, S_REG, S_UNREG,
  /* toolbar */
  S_TB_ADD, S_TB_EXTRACT, S_TB_TEST, S_TB_COPY, S_TB_MOVE, S_TB_DELETE,
  S_TB_INFO,
  /* address row */
  S_ADDR, S_BROWSE, S_UP, S_ROOTDIR,
  /* columns */
  S_COL_NAME, S_COL_SIZE, S_COL_PACKED, S_COL_TIME, S_COL_ATTR, S_COL_CRC,
  /* status line */
  S_READY, S_ST_OBJ, S_ST_SEL, S_ST_ITEMS,
  /* jobs */
  S_JOB_EXTRACT, S_JOB_TEST, S_JOB_ADD, S_JOB_DELETE, S_JOB_DONE, S_JOB_FAIL,
  /* dialogs */
  S_D_OPEN_TITLE, S_D_SAVE_TITLE, S_D_FILTER, S_D_FILTER_ALL,
  S_D_FOLDER_EXTRACT, S_D_FOLDER_ADD, S_D_FOLDER_COPY, S_D_FOLDER_MOVE,
  S_D_PASS_TITLE, S_D_PASS_TEXT, S_OK_BTN, S_CANCEL_BTN, S_CLOSE_BTN,
  S_ASK_DELETE, S_ASK_OVERWRITE,
  /* messages */
  S_ERR_HEADER, S_ERR_NOARC, S_ERR_OPEN, S_ERR_CREATE, S_ERR_UNSUPPORTED,
  /* options dialog */
  S_O_TITLE, S_O_TAB_SYS, S_O_TAB_7Z, S_O_TAB_FOLDER, S_O_TAB_EDITOR,
  S_O_TAB_SETTINGS, S_O_TAB_LANG, S_O_APPLY, S_O_HINT_SYS, S_O_HINT_7Z,
  S_O_HINT_FOLDER, S_O_EDITOR_PICK, S_O_PASS, S_O_SAVE_POS, S_O_LANG_LABEL,
  S_O_LANG_AUTO, S_O_LANG_ZH, S_O_LANG_EN, S_O_ASSOC, S_O_ENGINE,
  S_O_UNSUPPORTED, S_O_RESTART,
  /* about / info */
  S_ABOUT_TITLE, S_ABOUT_TEXT, S_INFO_TITLE, S_INFO_FMT,
  S_COUNT
};

const char *const *lang_table(int zh);

#endif
