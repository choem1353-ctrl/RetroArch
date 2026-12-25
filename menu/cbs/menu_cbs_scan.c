/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <file/file_path.h>
#include <compat/strl.h>
#include <string/stdstring.h>
#include <lists/string_list.h>
#include <streams/file_stream.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "../menu_driver.h"
#include "../menu_cbs.h"
#include "../menu_setting.h"
#include "../../msg_hash_lbl_str.h"
#include "../../input/input_remapping.h"
#include "../../input/input_driver.h"

#include "../../config.def.h"
#include "../../configuration.h"
#include "../../driver.h"
#include "../../tasks/tasks_internal.h"
#ifdef HAVE_EASY_MODE
#include "../../manual_content_scan.h"
#endif
#ifdef __MACH__
#include <TargetConditionals.h>
#endif

#if defined(HAVE_LIBRETRODB) && defined(HAVE_EASY_MODE)
/* A folder being scanned for the first time */
static char easy_scan_new_dir[DIR_MAX_LENGTH];

enum easy_scan_mode
{
   EASY_SCAN_LOOSE = 0, /* keep unmatched files, under their file name */
   EASY_SCAN_STRICT,    /* only what the database knows */
   EASY_SCAN_DAT        /* archives named in the bundled arcade DAT */
};

/* Playlist (and database) name, bundled core, extensions.
 * PSP and PS2 share extensions: PS2 takes only discs its database
 * knows by serial, PSP the rest. */
static const struct
{
   const char *name;
   const char *core;
   const char *exts;
   enum easy_scan_mode mode;
} easy_systems[] = {
   { "Sony - PlayStation 2",                           "play",           "iso chd",          EASY_SCAN_STRICT },
   { "Sony - PlayStation Portable",                    "ppsspp",         "iso cso",          EASY_SCAN_LOOSE },
   { "Nintendo - Game Boy Advance",                    "mgba",           "gba",              EASY_SCAN_LOOSE },
   { "Nintendo - Nintendo DS",                         "melondsds",      "nds",              EASY_SCAN_LOOSE },
   { "Nintendo - Nintendo 3DS",                        "azahar",         "3ds cci cxi 3dsx", EASY_SCAN_LOOSE },
   { "Nintendo - Super Nintendo Entertainment System", "snes9x",         "sfc smc",          EASY_SCAN_LOOSE },
   { "Nintendo - Nintendo Entertainment System",       "fceumm",         "nes",              EASY_SCAN_LOOSE },
   { "Nintendo - Game Boy",                            "gambatte",       "gb",               EASY_SCAN_LOOSE },
   { "Nintendo - Game Boy Color",                      "gambatte",       "gbc",              EASY_SCAN_LOOSE },
   { "Bandai - WonderSwan",                            "mednafen_wswan", "ws",               EASY_SCAN_LOOSE },
   { "Bandai - WonderSwan Color",                      "mednafen_wswan", "wsc",              EASY_SCAN_LOOSE },
   { "SNK - Neo Geo",                                  "fbneo",          "zip",              EASY_SCAN_DAT }
};
#endif

#ifndef BIND_ACTION_SCAN
#define BIND_ACTION_SCAN(cbs, name) (cbs)->action_scan = (name)
#endif

#ifdef HAVE_LIBRETRODB
void handle_dbscan_finished(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   if (menu_st->driver_ctx->environ_cb)
      menu_st->driver_ctx->environ_cb(MENU_ENVIRON_RESET_HORIZONTAL_LIST,
            NULL, menu_st->userdata);
}

#if defined(HAVE_LIBRETRODB) && defined(HAVE_EASY_MODE)
static void easy_scan_item(const char *name,
      enum task_dbscan_outcome outcome,
      const task_dbscan_result_t *res, void *user_data)
{
   if (res)
      handle_dbscan_finished(NULL, NULL, NULL, NULL);
}

static playlist_t *easy_playlist_init(const char *name, bool must_exist)
{
   playlist_config_t config;
   char path[PATH_MAX_LENGTH];
   settings_t *settings       = config_get_ptr();
   size_t _len                = fill_pathname_join_special(path,
         settings->paths.directory_playlist, name, sizeof(path));

   strlcpy(path + _len, ".lpl", sizeof(path) - _len);
   if (must_exist && !path_is_valid(path))
      return NULL;

   config.capacity            = COLLECTION_SIZE;
   config.old_format          = settings->bools.playlist_use_old_format;
   config.compress            = settings->bools.playlist_compression;
   config.fuzzy_archive_match = settings->bools.playlist_fuzzy_archive_match;
   config.autofix_paths       = false;
   playlist_config_set_base_content_directory(&config, NULL);
   playlist_config_set_path(&config, path);
   return playlist_init(&config);
}

/* Rebuilds the playlist of every system's games, each entry
 * carrying its system's core */
static size_t easy_build_all_games(void)
{
   size_t i;
   size_t count    = 0;
   playlist_t *ps2 = NULL;
   playlist_t *all = easy_playlist_init(MENU_EASY_ALL_GAMES, false);

   if (!all)
      return 0;
   playlist_clear(all);

   /* The playlist remembers every folder scanned, '|' separated,
    * for menu_easy_refresh_games() */
   if (*easy_scan_new_dir)
   {
      const char *dirs = playlist_get_scan_content_dir(all);
      size_t len       = strlen(easy_scan_new_dir) + 2
            + (dirs ? strlen(dirs) : 0);
      char *joined     = (char*)malloc(len);

      if (joined)
      {
         size_t _len = 0;
         if (dirs && *dirs)
         {
            _len            = strlcpy(joined, dirs, len);
            joined[_len++]  = '|';
         }
         strlcpy(joined + _len, easy_scan_new_dir, len - _len);
         playlist_set_scan_content_dir(all, joined);
         free(joined);
      }
      *easy_scan_new_dir = '\0';
   }

   for (i = 0; i < ARRAY_SIZE(easy_systems); i++)
   {
      size_t j;
      bool changed       = false;
      bool is_ps2        = (i == 0);
      playlist_t *pl     = easy_playlist_init(easy_systems[i].name, true);
      const char *c_path = playlist_get_default_core_path(pl);
      const char *c_name = playlist_get_default_core_name(pl);

      if (!pl)
         continue;

      for (j = playlist_size(pl); j-- > 0;)
      {
         struct playlist_entry entry;
         const struct playlist_entry *src = NULL;

         playlist_get_index(pl, j, &src);
         if (!src)
            continue;
         if (ps2 && playlist_entry_exists(ps2, src->path))
         {
            playlist_delete_index(pl, j);
            changed = true;
            continue;
         }
         entry           = *src;
         entry.core_path = (char*)c_path;
         entry.core_name = (char*)c_name;
         playlist_push_unchecked(all, &entry);
      }

      if (!playlist_size(pl))
      {
         /* A scan that found nothing leaves no console behind */
         char path[PATH_MAX_LENGTH];
         strlcpy(path, playlist_get_conf_path(pl), sizeof(path));
         playlist_free(pl);
         filestream_delete(path);
         continue;
      }
      if (changed)
         playlist_write_file(pl);
      if (is_ps2)
         ps2 = pl;
      else
         playlist_free(pl);
   }

   if (ps2)
      playlist_free(ps2);
   playlist_qsort(all);
   count = playlist_size(all);
   if (count)
      playlist_write_file(all);
   playlist_free(all);
   return count;
}

static void easy_scan_done(const task_dbscan_chain_result_t *res,
      void *user_data)
{
   char msg[256];
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t count               = easy_build_all_games();

   if (res->cancelled)
      return;
   if (count)
      snprintf(msg, sizeof(msg),
            msg_hash_to_str(MSG_EASY_GAMES_READY), (unsigned)count);
   else
      strlcpy(msg, msg_hash_to_str(MSG_EASY_NO_GAMES_FOUND), sizeof(msg));
   runloop_msg_queue_push(msg, strlen(msg), 1, 300, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);

   menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   if (count)
      menu_easy_open_all_games();
}

/* One scan per bundled system of each of the '|' separated @dirs, each
 * into the playlist named after its database, with the bundled core */
static bool easy_scan_directories(const char *dirs)
{
   size_t i, d;
   size_t count;
   task_dbscan_item_t *items = NULL;
   struct string_list *list  = string_split(dirs, "|");

   if (!list || !list->size)
   {
      if (list)
         string_list_free(list);
      return false;
   }

   count = ARRAY_SIZE(easy_systems) * list->size;
   items = (task_dbscan_item_t*)calloc(count, sizeof(*items));
   if (!items)
   {
      string_list_free(list);
      return false;
   }

   for (d = 0; d < list->size; d++)
   {
      for (i = 0; i < ARRAY_SIZE(easy_systems); i++)
      {
         task_dbscan_item_t *item            =
               &items[d * ARRAY_SIZE(easy_systems) + i];
         manual_content_scan_overrides_t *ov =
               manual_content_scan_overrides_new();

         item->kind      = TASK_DBSCAN_ITEM_PATH;
         item->arg       = strdup(list->elems[d].data);
         item->overrides = ov;
         if (!ov)
            continue;

         ov->playlist = strdup(easy_systems[i].name);
         ov->core     = strdup(easy_systems[i].core);
         ov->exts     = strdup(easy_systems[i].exts);
         if (easy_systems[i].mode == EASY_SCAN_DAT)
         {
            char dat[PATH_MAX_LENGTH];
            fill_pathname_join_special(dat,
                  config_get_ptr()->paths.path_content_database,
                  "easy-neogeo.dat", sizeof(dat));
            ov->dat   = strdup(dat);
         }
         else
         {
            ov->database = strdup(easy_systems[i].name);
            ov->match    = (easy_systems[i].mode == EASY_SCAN_STRICT)
                  ? MANUAL_CONTENT_SCAN_USE_DB_STRICT
                  : MANUAL_CONTENT_SCAN_USE_DB_LOOSE;
            ov->flags    = MANUAL_CONTENT_SCAN_OVR_MATCH;
         }
      }
   }
   string_list_free(list);

   /* The chain owns the items, also when it refuses them */
   return task_push_dbscan_chain(items, count, easy_scan_item,
         easy_scan_done, NULL);
}

static bool easy_scan_directory(const char *dir)
{
   bool known       = false;
   playlist_t *all  = easy_playlist_init(MENU_EASY_ALL_GAMES, true);
   const char *dirs = playlist_get_scan_content_dir(all);

   if (dirs && *dirs)
   {
      struct string_list *list = string_split(dirs, "|");
      known = list && string_list_find_elem(list, dir);
      if (list)
         string_list_free(list);
   }
   if (all)
      playlist_free(all);

   if (!easy_scan_directories(dir))
      return false;
   if (!known)
      strlcpy(easy_scan_new_dir, dir, sizeof(easy_scan_new_dir));
   return true;
}

void menu_easy_refresh_games(void)
{
   playlist_t *all  = easy_playlist_init(MENU_EASY_ALL_GAMES, true);
   const char *dirs = playlist_get_scan_content_dir(all);

   if (dirs && *dirs)
      easy_scan_directories(dirs);
   if (all)
      playlist_free(all);
}
#endif

#ifdef HAVE_LIBRETRODB
int action_scan_file(const char *path,
      const char *label, unsigned type, size_t idx)
{
#if TARGET_OS_IPHONE
   char dir_path[DIR_MAX_LENGTH];
#endif
   char fullpath[PATH_MAX_LENGTH];
   const char *menu_path          = NULL;

   menu_entries_get_last_stack(&menu_path, NULL, NULL, NULL, NULL);

#if TARGET_OS_IPHONE
   fill_pathname_expand_special(dir_path, menu_path, sizeof(dir_path));
   menu_path = dir_path;
#endif

   fill_pathname_join_special(fullpath, menu_path, path, sizeof(fullpath));

   task_push_dbscan_known(fullpath, false, handle_dbscan_finished, NULL);

   return 0;
}
#endif

int action_scan_directory(const char *path,
      const char *label, unsigned type, size_t idx)
{
#if TARGET_OS_IPHONE
   char dir_path[DIR_MAX_LENGTH];
#endif
   char fullpath[PATH_MAX_LENGTH];
   const char *menu_path          = NULL;

   menu_entries_get_last_stack(&menu_path, NULL, NULL, NULL, NULL);

#if TARGET_OS_IPHONE
   fill_pathname_expand_special(dir_path, menu_path, sizeof(dir_path));
   menu_path = dir_path;
#endif

   if (path)
      fill_pathname_join_special(fullpath, menu_path, path, sizeof(fullpath));
   else
      strlcpy(fullpath, menu_path, sizeof(fullpath));

#ifdef HAVE_EASY_MODE
   /* Back to the consoles, where the scan's playlists turn up */
   if (easy_scan_directory(fullpath))
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      menu_entries_flush_stack(MENU_ENUM_LABEL_MAIN_MENU_STR, 0);
      filebrowser_clear_type();
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   }
#else
   task_push_dbscan_known(fullpath, true, handle_dbscan_finished, NULL);
#endif

   return 0;
}
#endif

extern int action_cycle_thumbnail(unsigned mode);
int action_switch_thumbnail(const char *path,
      const char *label, unsigned type, size_t idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t selection           = menu_st->selection_ptr;
   const char *menu_ident     = menu_driver_ident();
   settings_t *settings       = config_get_ptr();
   bool switch_enabled        = true;
#ifdef HAVE_RGUI
   switch_enabled             = !string_is_equal(menu_ident, "rgui");
#endif

   if (!settings)
      return -1;

   /* RGUI has its own cycling for thumbnails in order to allow
    * cycling all images in fullscreen mode.
    * For other menu drivers, we cycle through available thumbnail
    * types and skip if already visible. */
   if (switch_enabled)
   {
      if (settings->uints.gfx_thumbnails)
         action_cycle_thumbnail(MENU_ACTION_CYCLE_THUMBNAIL_PRIMARY);
      else
         action_cycle_thumbnail(MENU_ACTION_CYCLE_THUMBNAIL_SECONDARY);

      if (menu_st->driver_ctx)
      {
         if (menu_st->driver_ctx->update_thumbnail_path)
         {
            menu_st->driver_ctx->update_thumbnail_path(
                  menu_st->userdata, (unsigned)selection, 'L');
            menu_st->driver_ctx->update_thumbnail_path(
                  menu_st->userdata, (unsigned)selection, 'R');
         }
         if (menu_st->driver_ctx->update_thumbnail_image)
            menu_st->driver_ctx->update_thumbnail_image(menu_st->userdata);
      }
   }

   return 0;
}

static int action_scan_input_desc(const char *path,
      const char *label, unsigned type, size_t idx)
{
   const char *menu_label         = NULL;
   unsigned key                   = 0;
   unsigned user_idx              = 0;
   struct retro_keybind *target   = NULL;

   menu_entries_get_last_stack(NULL, &menu_label, NULL, NULL, NULL);

   if (string_is_equal(menu_label,
            MENU_ENUM_LABEL_DEFERRED_REMAPPINGS_PORT_LIST_STR))
   {
      settings_t *settings = config_get_ptr();
      int type_begin       = (type >= MENU_SETTINGS_INPUT_DESC_KBD_BEGIN)
            ? MENU_SETTINGS_INPUT_DESC_KBD_BEGIN : MENU_SETTINGS_INPUT_DESC_BEGIN;

      user_idx = (type - type_begin) / RARCH_ANALOG_BIND_LIST_END;
      key      = (type - type_begin) - RARCH_ANALOG_BIND_LIST_END * user_idx;

      if (     type >= MENU_SETTINGS_INPUT_DESC_BEGIN
            && type <= MENU_SETTINGS_INPUT_DESC_END)
         input_config_set_remap_id(user_idx, key, RARCH_UNMAPPED);
      else if (type >= MENU_SETTINGS_INPUT_DESC_KBD_BEGIN
            && type <= MENU_SETTINGS_INPUT_DESC_KBD_END)
         settings->uints.input_keymapper_ids[user_idx][key] = RETROK_UNKNOWN;

      return 0;
   }
   else if (string_is_equal(menu_label,
            MENU_ENUM_LABEL_DEFERRED_USER_BINDS_LIST_STR))
   {
      size_t first_bind = 0;
      char port_str     = atoi(&label[1]);
      /* menu_entry_t carries the entry's path/label/value strings
       * inline -- several KiB even at console path lengths -- so it
       * is heap-held here rather than framed on the menu task stack. */
      menu_entry_t *entry = (menu_entry_t*)malloc(sizeof(*entry));

      if (!entry)
         return -1;

      user_idx = (unsigned)(port_str - 1);

      /* Skip non-bind menu elements */
      MENU_ENTRY_INITIALIZE((*entry));

      while (first_bind < idx)
      {
         menu_entry_get(entry, 0, first_bind, NULL, false);

         if (entry->setting_type == ST_BIND)
            break;

         first_bind++;
      }

      free(entry);

      key = (unsigned)(idx - first_bind);

      /* Select the reorderer bind */
      key = (key < RARCH_ANALOG_BIND_LIST_END) ? input_config_bind_order[key] : key;
   }
   else
      key = input_config_translate_str_to_bind_id(label);

   target = input_config_bind_edit(user_idx, key);

   if (target)
   {
      /* Clear mapping bit */
      input_keyboard_mapping_bits(0, RETRO_KEYBIND_KEY(target));

      RETRO_KEYBIND_SET_KEY(target, RETROK_UNKNOWN);
      target->joykey  = NO_BTN;
      target->joyaxis = AXIS_NONE;
      RETRO_KEYBIND_SET_MBUTTON(target, NO_BTN);
   }

   return 0;
}

static int action_scan_video_font_path(const char *path,
      const char *label, unsigned type, size_t idx)
{
   int reinit_flags = DRIVER_VIDEO_AND_INPUT_MASK;
   settings_t *settings       = config_get_ptr();

   strlcpy_lit(settings->paths.path_font, "null", sizeof(settings->paths.path_font));

   /* Same route as the value-change handler: rebuild the OSD font in
    * place, and reinitialise only where a driver keeps its own. */
   if (!font_driver_reinit_osd(settings->paths.path_font,
            settings->floats.video_font_size))
      command_event(CMD_EVENT_REINIT, &reinit_flags);

   return 0;
}

#ifdef HAVE_XMB
static int action_scan_video_xmb_font(const char *path,
      const char *label, unsigned type, size_t idx)
{
   settings_t *settings       = config_get_ptr();

   /* The menu driver watches this path and rebuilds its fonts on
    * the next frame. */
   strlcpy_lit(settings->paths.path_menu_xmb_font, "null", sizeof(settings->paths.path_menu_xmb_font));

   return 0;
}
#endif

#ifdef HAVE_OZONE
static int action_scan_video_ozone_font(const char *path,
      const char *label, unsigned type, size_t idx)
{
   settings_t *settings       = config_get_ptr();

   /* The menu driver watches this path and rebuilds its fonts on
    * the next frame. */
   strlcpy_lit(settings->paths.path_menu_ozone_font, "null", sizeof(settings->paths.path_menu_ozone_font));

   return 0;
}
#endif

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
static int action_scan_video_shader_opacity_toggle(const char *path,
      const char *label, unsigned type, size_t idx)
{
   settings_t *settings             = config_get_ptr();
   const char *menu_ident           = menu_driver_ident();
   static float framebuffer_opacity = -1;
   static float wallpaper_opacity   = -1;
#ifdef HAVE_XMB
   static int xmb_alpha_factor      = -1;
#endif

   if (string_is_equal(menu_ident, "rgui"))
      return 0;

   /* Remember current settings */
   if (framebuffer_opacity < 0)
      framebuffer_opacity = settings->floats.menu_framebuffer_opacity;
   if (wallpaper_opacity < 0)
      wallpaper_opacity = settings->floats.menu_wallpaper_opacity;

#ifdef HAVE_XMB
   if (xmb_alpha_factor < 0)
      xmb_alpha_factor = settings->uints.menu_xmb_alpha_factor;
#endif

   /* Switch between off and current */
   if (settings->floats.menu_framebuffer_opacity == 0)
      settings->floats.menu_framebuffer_opacity = framebuffer_opacity ? framebuffer_opacity : DEFAULT_MENU_FRAMEBUFFER_OPACITY;
   else
      settings->floats.menu_framebuffer_opacity = 0;

   if (settings->floats.menu_wallpaper_opacity == 0)
      settings->floats.menu_wallpaper_opacity = wallpaper_opacity ? wallpaper_opacity : DEFAULT_MENU_WALLPAPER_OPACITY;
   else
      settings->floats.menu_wallpaper_opacity = 0;

#ifdef HAVE_XMB
   if (settings->uints.menu_xmb_alpha_factor == 0)
      settings->uints.menu_xmb_alpha_factor = xmb_alpha_factor ? xmb_alpha_factor : DEFAULT_XMB_ALPHA_FACTOR;
   else
      settings->uints.menu_xmb_alpha_factor = 0;
#endif

   return 0;
}

static int action_scan_shader_num_passes(
      const char *path, const char *label,
      unsigned type, size_t idx)
{
   return menu_shader_manager_clear_num_passes(menu_shader_get());
}
#endif

static int menu_cbs_init_bind_scan_compare_type(menu_file_list_cbs_t *cbs,
      unsigned type)
{
   switch (type)
   {
#ifdef HAVE_LIBRETRODB
      case FILE_TYPE_DIRECTORY:
         BIND_ACTION_SCAN(cbs, action_scan_directory);
         return 0;
      case FILE_TYPE_CARCHIVE:
      case FILE_TYPE_PLAIN:
         BIND_ACTION_SCAN(cbs, action_scan_file);
         return 0;
#endif
      case FILE_TYPE_RPL_ENTRY:
         BIND_ACTION_SCAN(cbs, action_switch_thumbnail);
         return 0;

      case FILE_TYPE_NONE:
      default:
         break;
   }

   if (     type >= MENU_SETTINGS_INPUT_DESC_BEGIN
         && type <= MENU_SETTINGS_INPUT_DESC_END)
   {
      BIND_ACTION_SCAN(cbs, action_scan_input_desc);
   }
   else if (type >= MENU_SETTINGS_INPUT_DESC_KBD_BEGIN
         && type <= MENU_SETTINGS_INPUT_DESC_KBD_END)
   {
      BIND_ACTION_SCAN(cbs, action_scan_input_desc);
   }

   return -1;
}

int menu_cbs_init_bind_scan(menu_file_list_cbs_t *cbs,
      const char *path, const char *label, unsigned type, size_t idx)
{
   if (!cbs)
      return -1;

   BIND_ACTION_SCAN(cbs, NULL);

   if (cbs->setting)
   {
      switch (cbs->setting->type)
      {
         case ST_BIND:
            BIND_ACTION_SCAN(cbs, action_scan_input_desc);
            return 0;
         case ST_PATH:
            if (string_is_equal(label, MENU_ENUM_LABEL_VIDEO_FONT_PATH_STR))
            {
               BIND_ACTION_SCAN(cbs, action_scan_video_font_path);
               return 0;
            }
#ifdef HAVE_XMB
            else if (string_is_equal(label, MENU_ENUM_LABEL_XMB_FONT_STR))
            {
               BIND_ACTION_SCAN(cbs, action_scan_video_xmb_font);
               return 0;
            }
#endif
#ifdef HAVE_OZONE
            else if (string_is_equal(label, MENU_ENUM_LABEL_OZONE_FONT_STR))
            {
               BIND_ACTION_SCAN(cbs, action_scan_video_ozone_font);
               return 0;
            }
#endif
            break;
         default:
         case ST_NONE:
            break;
      }
   }

   if (cbs->enum_idx != MSG_UNKNOWN)
   {
      switch (cbs->enum_idx)
      {
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PREPEND:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_APPEND:
         case MENU_ENUM_LABEL_VIDEO_SHADER_NUM_PASSES:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
            BIND_ACTION_SCAN(cbs, action_scan_shader_num_passes);
#endif
            break;
         case MENU_ENUM_LABEL_VIDEO_SHADER_PARAMETERS:
         case MENU_ENUM_LABEL_SHADER_PARAMETERS_ENTRY:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
            BIND_ACTION_SCAN(cbs, action_scan_video_shader_opacity_toggle);
#endif
            break;
         default:
            break;
      }
   }

   menu_cbs_init_bind_scan_compare_type(cbs, type);

   return -1;
}
