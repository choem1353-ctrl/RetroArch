/*  RetroArch - A frontend for libretro.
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

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <boolean.h>

#include <compat/strl.h>
#include <string/stdstring.h>
#include <file/file_path.h>
#include <lists/dir_list.h>
#include <lists/string_list.h>
#include <streams/file_stream.h>
#include <encodings/crc32.h>

#include "../configuration.h"
#include "../paths.h"
#include "../msg_hash.h"
#include "tasks_internal.h"

#ifdef HAVE_EASY_MODE

#define EASY_BACKUP_DIRS       4
#define EASY_BACKUP_CHUNK      (64 * 1024)
#define EASY_BACKUP_CD_BATCH   64
/* A ZIP without the ZIP64 extension holds this much */
#define EASY_BACKUP_MAX_FILES  0xFFFF
#define EASY_BACKUP_MAX_OFFSET 0xFFFFFFFFu

enum easy_backup_status
{
   EASY_BACKUP_LIST = 0,
   EASY_BACKUP_NEXT_FILE,
   EASY_BACKUP_COPY,
   EASY_BACKUP_DIRECTORY,
   EASY_BACKUP_END
};

typedef struct
{
   struct string_list *files;
   size_t *name_off;       /* where each path's name in the ZIP starts */
   uint32_t *crc;
   uint32_t *size;
   uint32_t *offset;       /* of each local header */
   uint8_t *chunk;
   RFILE *out;
   RFILE *in;
   size_t idx;
   uint32_t pos;           /* octets written so far */
   uint32_t cd_offset;
   uint16_t dos_time;
   uint16_t dos_date;
   enum easy_backup_status status;
   bool failed;
   char dirs[EASY_BACKUP_DIRS][DIR_MAX_LENGTH];
   char out_path[PATH_MAX_LENGTH];
} easy_backup_handle_t;

static void easy_backup_put16(uint8_t *p, uint16_t v)
{
   p[0] = (uint8_t)(v & 0xFF);
   p[1] = (uint8_t)(v >> 8);
}

static void easy_backup_put32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)(v & 0xFF);
   p[1] = (uint8_t)((v >> 8) & 0xFF);
   p[2] = (uint8_t)((v >> 16) & 0xFF);
   p[3] = (uint8_t)(v >> 24);
}

static bool easy_backup_write(easy_backup_handle_t *h,
      const void *data, size_t len)
{
   if (     len > EASY_BACKUP_MAX_OFFSET - h->pos
         || filestream_write(h->out, data, (int64_t)len) != (int64_t)len)
      return false;
   h->pos += (uint32_t)len;
   return true;
}

/* Local file header, or with @central the central directory's */
static bool easy_backup_write_header(easy_backup_handle_t *h,
      size_t idx, bool central)
{
   uint8_t hdr[46];
   uint8_t *p       = hdr;
   const char *name = h->files->elems[idx].data + h->name_off[idx];
   size_t name_len  = strlen(name);

   memset(hdr, 0, sizeof(hdr));
   easy_backup_put32(p, central ? 0x02014b50 : 0x04034b50);
   p += 4;
   if (central)
   {
      easy_backup_put16(p, 20);
      p += 2;
   }
   easy_backup_put16(p,      20);              /* version needed */
   easy_backup_put16(p + 2,  0x0800);          /* UTF-8 names */
   easy_backup_put16(p + 6,  h->dos_time);     /* method 0: stored */
   easy_backup_put16(p + 8,  h->dos_date);
   easy_backup_put32(p + 10, h->crc[idx]);
   easy_backup_put32(p + 14, h->size[idx]);
   easy_backup_put32(p + 18, h->size[idx]);
   easy_backup_put16(p + 22, (uint16_t)name_len);
   if (central)
      easy_backup_put32(hdr + 42, h->offset[idx]);

   return easy_backup_write(h, hdr, central ? 46 : 30)
       && easy_backup_write(h, name, name_len);
}

static bool easy_backup_list(easy_backup_handle_t *h)
{
   size_t i, j;
   char out_dir[DIR_MAX_LENGTH];
   size_t counts[EASY_BACKUP_DIRS];
   size_t first = 0;

   fill_pathname_basedir(out_dir, h->out_path, sizeof(out_dir));

   for (i = 0; i < EASY_BACKUP_DIRS; i++)
   {
      size_t before = h->files ? h->files->size : 0;

      if (*h->dirs[i] && path_is_directory(h->dirs[i]))
      {
         if (!h->files)
            h->files = dir_list_new(h->dirs[i], NULL,
                  false, true, true, true);
         else
            dir_list_append(h->files, h->dirs[i], NULL,
                  false, true, true, true);
      }
      counts[i] = (h->files ? h->files->size : 0) - before;
   }

   if (     !h->files
         || !h->files->size
         || h->files->size > EASY_BACKUP_MAX_FILES)
      return false;

   h->name_off = (size_t*)malloc(h->files->size * sizeof(size_t));
   h->crc      = (uint32_t*)calloc(h->files->size, sizeof(uint32_t));
   h->size     = (uint32_t*)calloc(h->files->size, sizeof(uint32_t));
   h->offset   = (uint32_t*)calloc(h->files->size, sizeof(uint32_t));
   h->chunk    = (uint8_t*)malloc(EASY_BACKUP_CHUNK);
   if (!h->name_off || !h->crc || !h->size || !h->offset || !h->chunk)
      return false;

   for (i = 0; i < EASY_BACKUP_DIRS; i++)
   {
      size_t off = path_basename(h->dirs[i]) - h->dirs[i];
      for (j = 0; j < counts[i]; j++)
      {
         /* Names in a ZIP are '/' separated */
         char *sep = h->files->elems[first + j].data + off;
         for (; *sep; sep++)
            if (*sep == '\\')
               *sep = '/';
         h->name_off[first + j] = off;
      }
      first += counts[i];
   }

   path_mkdir(out_dir);
   h->out = filestream_open(h->out_path, RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   return h->out != NULL;
}

/* After a file's data: its CRC and size go back into its header */
static bool easy_backup_close_file(easy_backup_handle_t *h)
{
   uint8_t fix[12];

   filestream_close(h->in);
   h->in = NULL;

   easy_backup_put32(fix,     h->crc[h->idx]);
   easy_backup_put32(fix + 4, h->size[h->idx]);
   easy_backup_put32(fix + 8, h->size[h->idx]);

   return filestream_seek(h->out, (int64_t)h->offset[h->idx] + 14,
               RETRO_VFS_SEEK_POSITION_START) == 0
       && filestream_write(h->out, fix, sizeof(fix)) == sizeof(fix)
       && filestream_seek(h->out, (int64_t)h->pos,
               RETRO_VFS_SEEK_POSITION_START) == 0;
}

static bool easy_backup_end(easy_backup_handle_t *h)
{
   uint8_t eocd[22];

   memset(eocd, 0, sizeof(eocd));
   easy_backup_put32(eocd,      0x06054b50);
   easy_backup_put16(eocd + 8,  (uint16_t)h->files->size);
   easy_backup_put16(eocd + 10, (uint16_t)h->files->size);
   easy_backup_put32(eocd + 12, h->pos - h->cd_offset);
   easy_backup_put32(eocd + 16, h->cd_offset);
   return easy_backup_write(h, eocd, sizeof(eocd));
}

static void task_easy_backup_handler(retro_task_t *task)
{
   easy_backup_handle_t *h = (easy_backup_handle_t*)task->state;
   bool ok                 = true;

   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
      ok = false;
   else
   {
      switch (h->status)
      {
         case EASY_BACKUP_LIST:
            ok        = easy_backup_list(h);
            h->status = EASY_BACKUP_NEXT_FILE;
            break;
         case EASY_BACKUP_NEXT_FILE:
            if (h->idx >= h->files->size)
            {
               h->idx       = 0;
               h->cd_offset = h->pos;
               h->status    = EASY_BACKUP_DIRECTORY;
               break;
            }
            h->offset[h->idx] = h->pos;
            h->in             = filestream_open(
                  h->files->elems[h->idx].data,
                  RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE);
            ok                = h->in
                  && easy_backup_write_header(h, h->idx, false);
            h->status         = EASY_BACKUP_COPY;
            break;
         case EASY_BACKUP_COPY:
            {
               int64_t n = filestream_read(h->in, h->chunk,
                     EASY_BACKUP_CHUNK);

               if (n > 0)
               {
                  h->crc[h->idx]   = encoding_crc32(h->crc[h->idx],
                        h->chunk, (size_t)n);
                  h->size[h->idx] += (uint32_t)n;
                  ok               = easy_backup_write(h, h->chunk,
                        (size_t)n);
               }
               else
               {
                  ok        = (n == 0) && easy_backup_close_file(h);
                  h->idx++;
                  h->status = EASY_BACKUP_NEXT_FILE;
                  task_set_progress(task, (int8_t)
                        ((h->idx * 100) / h->files->size));
               }
            }
            break;
         case EASY_BACKUP_DIRECTORY:
            {
               size_t end = h->idx + EASY_BACKUP_CD_BATCH;

               for (; ok && h->idx < end && h->idx < h->files->size;
                     h->idx++)
                  ok = easy_backup_write_header(h, h->idx, true);
               if (h->idx >= h->files->size)
                  h->status = EASY_BACKUP_END;
            }
            break;
         case EASY_BACKUP_END:
            ok = easy_backup_end(h);
            if (ok)
            {
               const char *done = msg_hash_to_str(MSG_EASY_BACKUP_DONE);
               size_t len       = strlen(done) + strlen(h->out_path) + 1;
               char *msg        = (char*)malloc(len);

               if (msg)
               {
                  size_t _len = strlcpy(msg, done, len);
                  strlcpy(msg + _len, h->out_path, len - _len);
                  task_free_title(task);
                  task_set_title(task, msg);
               }
               task_set_progress(task, 100);
               task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
               return;
            }
            break;
      }
   }

   if (!ok)
   {
      h->failed = true;
      task_free_title(task);
      task_set_title(task,
            strdup(msg_hash_to_str(MSG_EASY_BACKUP_FAILED)));
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
   }
}

static void task_easy_backup_cleanup(retro_task_t *task)
{
   easy_backup_handle_t *h = (easy_backup_handle_t*)task->state;

   if (!h)
      return;
   if (h->in)
      filestream_close(h->in);
   if (h->out)
      filestream_close(h->out);
   /* Half a ZIP is of no use to anyone */
   if (h->failed)
      filestream_delete(h->out_path);
   if (h->files)
      dir_list_free(h->files);
   free(h->name_off);
   free(h->crc);
   free(h->size);
   free(h->offset);
   free(h->chunk);
   free(h);
   task->state = NULL;
}

bool task_push_easy_backup(void)
{
   char name[64];
   time_t now              = time(NULL);
   const struct tm *tm     = localtime(&now);
   settings_t *settings    = config_get_ptr();
   retro_task_t *task      = NULL;
   easy_backup_handle_t *h = (easy_backup_handle_t*)calloc(1, sizeof(*h));

   if (!h || !tm)
      goto error;

   strlcpy(h->dirs[0], dir_get_ptr(RARCH_DIR_SAVEFILE),
         sizeof(h->dirs[0]));
   strlcpy(h->dirs[1], dir_get_ptr(RARCH_DIR_SAVESTATE),
         sizeof(h->dirs[1]));
   strlcpy(h->dirs[2], settings->paths.directory_playlist,
         sizeof(h->dirs[2]));
   strlcpy(h->dirs[3], settings->paths.directory_thumbnails,
         sizeof(h->dirs[3]));

   h->dos_time = (uint16_t)((tm->tm_hour << 11) | (tm->tm_min << 5)
         | (tm->tm_sec / 2));
   h->dos_date = (uint16_t)(((tm->tm_year - 80) << 9)
         | ((tm->tm_mon + 1) << 5) | tm->tm_mday);

   snprintf(name, sizeof(name),
         "easy-game-backup-%04d%02d%02d-%02d%02d%02d.zip",
         tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
         tm->tm_hour, tm->tm_min, tm->tm_sec);
   fill_pathname_join_special(h->out_path,
         settings->paths.directory_core_assets, name,
         sizeof(h->out_path));

   if (!(task = task_init()))
      goto error;

   task->handler     = task_easy_backup_handler;
   task->cleanup     = task_easy_backup_cleanup;
   task->state       = h;
   task->title       = strdup(msg_hash_to_str(MSG_EASY_BACKUP_RUNNING));
   task->progress_cb = task_window_progress_cb;

   if (task_queue_push(task))
      return true;

error:
   if (task)
   {
      task_free_title(task);
      free(task);
   }
   free(h);
   return false;
}
#endif
