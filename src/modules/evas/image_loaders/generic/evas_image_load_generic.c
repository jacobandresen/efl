#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include "evas_common_private.h"
#include "buildsystem.h"
#include "evas_private.h"

#include <stdio.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <ctype.h>

#ifdef _WIN32
# include <evil_private.h> /* mmap */
#else
# include <sys/mman.h>
# include <sys/wait.h>
# include <unistd.h>
# include <errno.h>
#endif

#ifndef O_BINARY
# define O_BINARY 0
#endif

typedef struct _Evas_Loader_Internal Evas_Loader_Internal;
struct _Evas_Loader_Internal
{
   Eina_File *f;
   const char *key;
   Evas_Image_Load_Opts *opts;
};

static Eina_Bool
illegal_char(const char *str)
{
   const char *p;

   for (p = str; *p; p++)
     {
        if (*p <  '-')  return EINA_TRUE;
        if (*p == '/')  return EINA_TRUE;
        if (*p == ';')  return EINA_TRUE;
        if (*p == ':')  return EINA_TRUE;
        if (*p == '<')  return EINA_TRUE;
        if (*p == '>')  return EINA_TRUE;
        if (*p == '?')  return EINA_TRUE;
        if (*p == '[')  return EINA_TRUE;
        if (*p == '\\') return EINA_TRUE;
        if (*p == ']')  return EINA_TRUE;
        if (*p == '`')  return EINA_TRUE;
        if (*p == '{')  return EINA_TRUE;
        if (*p == '|')  return EINA_TRUE;
        if (*p == '}')  return EINA_TRUE;
        if (*p == '~')  return EINA_TRUE;
        if (*p == 0x7f) return EINA_TRUE;
     }
   return EINA_FALSE;
}

#ifdef _WIN32
static void
escape_copy(const char *src, char *dst)
{
   const char *s;
   char *d;

   for (s = src, d = dst; *s; s++, d++)
     {
        if ((*s == ' ')  ||
            (*s == '\t') ||
            (*s == '\n') ||
            (*s == '\r') ||
            (*s == '!')  ||
            (*s == '"')  ||
            (*s == '#')  ||
            (*s == '$')  ||
            (*s == '%')  ||
            (*s == '&')  ||
            (*s == '\'') ||
            (*s == '(')  ||
            (*s == ')')  ||
            (*s == '*')  ||
            (*s == ';')  ||
            (*s == '<')  ||
            (*s == '>')  ||
            (*s == '?')  ||
            (*s == '[')  ||
            (*s == '\\') ||
            (*s == ']')  ||
            (*s == '^')  ||
            (*s == '`')  ||
            (*s == '{')  ||
            (*s == '|')  ||
            (*s == '}')  ||
            (*s == '~'))
          {
             *d = '\\';
             d++;
          }
        *d = *s;
     }
   *d = 0;
}
#endif

static void
dotcat(char *dest, const char *src)
{
   int len = strlen(dest);
   const char *s;
   char *d;

   for (d = dest + len, s = src; *s; d++, s++) *d = tolower(*s);
   *d = 0;
}

static Eina_Bool
_load(Eina_File *ef, const char *key,
      Emile_Image_Property *prop,
      Evas_Image_Load_Opts *opts,
      void *pixels,
      int *error, Eina_Bool get_data)
{
   Eina_Bool res = EINA_FALSE;
   int w = 0, h = 0, alpha = 0;
   const char *dot1 = NULL, *dot2 = NULL, *end, *p;
   char decoders[3][4096], buf[4096], intree[4096];
   const char *loader = "/evas/utils/evas_image_loader";
   char *img_loader = NULL;
   char *img_loader_alloc = NULL;
   const char *libdir;
   const char *filename;
   // eg $libdir/evas/generic_loaders
   size_t len;
   int decoders_num = 0, try_count = 0;
   int read_data = 0;
   char *tmpfname = NULL, *shmfname = NULL;
   DATA32 *body;
   FILE *f = NULL;
#ifndef _WIN32
   pid_t child_pid = -1;
#else
   char *cmd = NULL;
#endif

   /* Where the helper that can read this file is.
    *
    * Installed, they sit in $libdir/evas/utils with a symlink per extension
    * pointing at the one that handles it. Run from a build tree there is no
    * such directory: the helpers are under src/generic/evas, and asking for
    * the installed path either finds nothing -- so a video or a document has
    * no picture at all -- or finds a different build of EFL and runs that.
    */
   if (bs_binary_generic_get(intree, sizeof(intree), "evas", "evas_image_loader"))
     {
        img_loader = intree;
     }
   else
     {
        size_t loader_len;

        libdir = _evas_module_libdir_get();
        loader_len = strlen(libdir) + strlen(loader) + 1;
        img_loader_alloc = malloc(loader_len);
        if (!img_loader_alloc)
          {
             *error = EVAS_LOAD_ERROR_RESOURCE_ALLOCATION_FAILED;
             return EINA_FALSE;
          }
        snprintf(img_loader_alloc, loader_len, "%s%s", libdir, loader);
        img_loader = img_loader_alloc;
     }

   filename = eina_file_filename_get(ef);
   len = filename ? strlen(filename) : 0;
   if (len < 1)
     {
        *error = EVAS_LOAD_ERROR_DOES_NOT_EXIST;
        goto on_error;
     }
   end = filename + len;
   for (p = end - 1; p >= filename; p--)
     {
        if      ((!dot1) && (*p == '.')) dot1 = p;
        else if ((!dot2) && (*p == '.')) dot2 = p;
        else if ((dot1) && (dot2)) break;
    }
   if (dot2)
     {
        // double extn not too long
        if (((end - dot2) <= 10) && (!illegal_char(dot2)))
          {
             eina_strlcpy(&(decoders[decoders_num][0]), img_loader, 4001);
             dotcat(&(decoders[decoders_num][0]), dot2);
             decoders_num++;
          }
        // single extn not too long
        if (((end - dot1) <= 5) && (!illegal_char(dot1)))
          {
             eina_strlcpy(&(decoders[decoders_num][0]), img_loader, 4001);
             dotcat(&(decoders[decoders_num][0]), dot1);
             decoders_num++;
          }
        eina_strlcpy(decoders[decoders_num], img_loader, 4001);
        decoders_num++;
     }
   else if (dot1)
     {
        // single extn not too long
        if (((end - dot1) <= 5) && (!illegal_char(dot1)))
          {
             eina_strlcpy(&(decoders[decoders_num][0]), img_loader, 4001);
             dotcat(&(decoders[decoders_num][0]), dot1);
             decoders_num++;
          }
        eina_strlcpy(decoders[decoders_num], img_loader, 4001);
        decoders_num++;
     }
   else
     {
        eina_strlcpy(decoders[decoders_num], img_loader, 4001);
        decoders_num++;
     }

   for (try_count = 0; try_count < decoders_num; try_count++)
     {
        if (access(decoders[try_count], X_OK)) continue;

#ifndef _WIN32
        {
           int pipefd[2];
           char *argv[16];
           char opt_scale[32], opt_dpi[32], opt_w[32], opt_h[32];
           int argc = 0;

           argv[argc++] = decoders[try_count];
           argv[argc++] = (char *)filename;
           if (!get_data)
             argv[argc++] = "-head";
           if (key)
             {
                argv[argc++] = "-key";
                argv[argc++] = (char *)key;
             }
           if (opts->emile.scale_down_by > 1)
             {
                snprintf(opt_scale, sizeof(opt_scale), "%i", opts->emile.scale_down_by);
                argv[argc++] = "-opt-scale-down-by";
                argv[argc++] = opt_scale;
             }
           if (opts->emile.dpi > 0.0)
             {
                snprintf(opt_dpi, sizeof(opt_dpi), "%i", (int)(opts->emile.dpi * 1000.0));
                argv[argc++] = "-opt-dpi";
                argv[argc++] = opt_dpi;
             }
           if ((opts->emile.w > 0) && (opts->emile.h > 0))
             {
                snprintf(opt_w, sizeof(opt_w), "%i", opts->emile.w);
                snprintf(opt_h, sizeof(opt_h), "%i", opts->emile.h);
                argv[argc++] = "-opt-size";
                argv[argc++] = opt_w;
                argv[argc++] = opt_h;
             }
           argv[argc] = NULL;

           if (pipe(pipefd) != 0) continue;
           child_pid = fork();
           if (child_pid < 0)
             {
                close(pipefd[0]);
                close(pipefd[1]);
                continue;
             }
           if (child_pid == 0)
             {
                close(pipefd[0]);
                if (dup2(pipefd[1], STDOUT_FILENO) < 0) _exit(127);
                close(pipefd[1]);
                execv(decoders[try_count], argv);
                _exit(127);
             }
           close(pipefd[1]);
           f = fdopen(pipefd[0], "r");
           if (!f)
             {
                close(pipefd[0]);
                int status;
                while (waitpid(child_pid, &status, 0) < 0 && errno == EINTR) ;
                child_pid = -1;
                continue;
             }
           break;
        }
#else
        {
           size_t cmd_len = strlen(decoders[try_count]) + 1024 + (len * 2) +
                            (key ? strlen(key) * 2 : 0) + 1;
           cmd = malloc(cmd_len);
           if (!cmd)
             {
                *error = EVAS_LOAD_ERROR_RESOURCE_ALLOCATION_FAILED;
                goto on_error;
             }

           strcpy(cmd, decoders[try_count]);
           strcat(cmd, " ");
           escape_copy(filename, cmd + strlen(cmd));
           if (!get_data)
             strcat(cmd, " -head ");
           if (key)
             {
                strcat(cmd, " -key ");
                escape_copy(key, cmd + strlen(cmd));
             }
           if (opts->emile.scale_down_by > 1)
             {
                strcat(cmd, " -opt-scale-down-by ");
                snprintf(buf, sizeof(buf), "%i", opts->emile.scale_down_by);
                strcat(cmd, buf);
             }
           if (opts->emile.dpi > 0.0)
             {
                strcat(cmd, " -opt-dpi ");
                snprintf(buf, sizeof(buf), "%i", (int)(opts->emile.dpi * 1000.0));
                strcat(cmd, buf);
             }
           if ((opts->emile.w > 0) && (opts->emile.h > 0))
             {
                strcat(cmd, " -opt-size ");
                snprintf(buf, sizeof(buf), "%i %i", opts->emile.w, opts->emile.h);
                strcat(cmd, buf);
             }
           f = popen(cmd, "r");
           free(cmd);
           cmd = NULL;
           if (f) break;
        }
#endif
     }
   if (!f)
     {
        *error = EVAS_LOAD_ERROR_DOES_NOT_EXIST;
        goto on_error;
     }
   while (fgets(buf, sizeof(buf), f))
     {
        len = strlen(buf);
        if (len > 0)
          {
             if (buf[len - 1] == '\n') buf[len - 1] = 0;
             if (!strncmp(buf, "size ", 5))
               {
                  int tw = 0, th = 0;

                  len = sscanf(buf, "%*s %i %i", &tw, &th);
                  if (len == 2)
                    {
                       if ((tw > 0) && (th > 0))
                         {
                            w = tw;
                            h = th;
                         }
                    }
               }
             else if (!strncmp(buf, "alpha ", 6))
               {
                  int ta;

                  len = sscanf(buf, "%*s %i", &ta);
                  if (len == 1)
                    {
                       alpha = ta;
                    }
               }
             else if (!strncmp(buf, "tmpfile ", 8))
               {
                  tmpfname = buf + 8;
                  goto getdata;
               }
#ifdef HAVE_SHM_OPEN
             else if (!strncmp(buf, "shmfile ", 8))
               {
                  shmfname = buf + 8;
                  goto getdata;
               }
#endif
             else if (!strncmp(buf, "data", 4))
               {
                  read_data = 1;
                  goto getdata;
               }
             else if (!strncmp(buf, "done", 4))
               {
                  read_data = 2;
                  goto getdata;
               }
          }
     }
getdata:
   if ((!read_data) && (!tmpfname) && (!shmfname))
     {
        *error = EVAS_LOAD_ERROR_CORRUPT_FILE;
        goto on_error;
     }
   if ((w < 1) || (h < 1) || (w > IMG_MAX_SIZE) || (h > IMG_MAX_SIZE) ||
       IMG_TOO_BIG(w, h))
     {
        *error = EVAS_LOAD_ERROR_RESOURCE_ALLOCATION_FAILED;
        goto on_error;
     }

   if (!get_data)
     {
        if (alpha) prop->alpha = 1;
        prop->w = w;
        prop->h = h;
     }
   else
     {
        if ((int)prop->w != w ||
            (int)prop->h != h)
          {
             *error = EVAS_LOAD_ERROR_RESOURCE_ALLOCATION_FAILED;
             goto on_error;
          }
        body = pixels;

        if ((tmpfname) || (shmfname))
          {
             int fd = -1;
             size_t data_size = (size_t)w * (size_t)h * sizeof(DATA32);

             // open
             if (tmpfname)
                fd = open(tmpfname, O_RDONLY | O_BINARY, S_IRUSR);
#ifdef HAVE_SHM_OPEN
             else if (shmfname)
                fd = shm_open(shmfname, O_RDONLY, S_IRUSR);
#endif
             if (fd >= 0)
               {
                  struct stat st;
                  Eina_Bool mapped_ok = EINA_FALSE;

                  if ((fstat(fd, &st) == 0) && (st.st_size >= 0) &&
                      ((size_t)st.st_size >= data_size))
                    {
                       void *addr;

                       eina_mmap_safety_enabled_set(EINA_TRUE);

                       // mmap
                       addr = mmap(NULL, data_size,
                                   PROT_READ, MAP_SHARED, fd, 0);
                       if (addr != MAP_FAILED)
                         {
                            memcpy(body, addr, data_size);
                            munmap(addr, data_size);
                            mapped_ok = EINA_TRUE;
                         }
                    }
                  // close
                  if (tmpfname)
                    {
                       close(fd);
                       unlink(tmpfname);
                    }
#ifdef HAVE_SHM_OPEN
                  else if (shmfname)
                    {
                       close(fd);
                       shm_unlink(shmfname);
                    }
#endif
                  if (!mapped_ok)
                    {
                       *error = EVAS_LOAD_ERROR_CORRUPT_FILE;
                       goto on_error;
                    }
               }
             else
               {
                  *error = EVAS_LOAD_ERROR_RESOURCE_ALLOCATION_FAILED;
                  goto on_error;
               }
          }
        else if (read_data)
          {
             size_t data_size = (size_t)w * (size_t)h * sizeof(DATA32);

             if (fread(body, data_size, 1, f) != 1)
               {
                  *error = EVAS_LOAD_ERROR_CORRUPT_FILE;
                  goto on_error;
               }
          }
     }

   res = EINA_TRUE;
   *error = EVAS_LOAD_ERROR_NONE;

 on_error:
#ifndef _WIN32
   if (f) fclose(f);
   if (child_pid > 0)
     {
        int status;
        while (waitpid(child_pid, &status, 0) < 0 && errno == EINTR) ;
     }
#else
   free(cmd);
   if (f) pclose(f);
#endif
   free(img_loader_alloc);
   return res;
}

static void *
evas_image_load_file_open_generic(Eina_File *f, Eina_Stringshare *key,
				  Evas_Image_Load_Opts *opts,
				  Evas_Image_Animated *animated EINA_UNUSED,
				  int *error)
{
   Evas_Loader_Internal *loader;

   loader = calloc(1, sizeof (Evas_Loader_Internal));
   if (!loader)
     {
        *error = EVAS_LOAD_ERROR_RESOURCE_ALLOCATION_FAILED;
        return NULL;
     }

   loader->f = f;
   loader->key = eina_stringshare_ref(key);
   loader->opts = opts;
   return loader;
}

static void
evas_image_load_file_close_generic(void *loader_data)
{
   Evas_Loader_Internal *loader = loader_data;

   eina_stringshare_del(loader->key);
   free(loader);
}

static Eina_Bool
evas_image_load_file_head_generic(void *loader_data,
                                  Emile_Image_Property *prop,
                                  int *error)
{
   Evas_Loader_Internal *loader = loader_data;

   return _load(loader->f, loader->key, prop, loader->opts, NULL, error, EINA_FALSE);
}

static Eina_Bool
evas_image_load_file_data_generic(void *loader_data,
                                  Emile_Image_Property *prop,
                                  void *pixels,
                                  int *error)
{
   Evas_Loader_Internal *loader = loader_data;

   return _load(loader->f, loader->key, prop, loader->opts, pixels, error, EINA_TRUE);
}

Evas_Image_Load_Func evas_image_load_generic_func =
{
  EVAS_IMAGE_LOAD_VERSION,
  evas_image_load_file_open_generic,
  evas_image_load_file_close_generic,
  (void*) evas_image_load_file_head_generic,
  NULL,
  (void*) evas_image_load_file_data_generic,
  NULL,
  EINA_TRUE,
  EINA_FALSE
};

static int
module_open(Evas_Module *em)
{
   if (!em) return 0;
   em->functions = (void *)(&evas_image_load_generic_func);
   return 1;
}

static void
module_close(Evas_Module *em EINA_UNUSED)
{
}

static Evas_Module_Api evas_modapi =
{
   EVAS_MODULE_API_VERSION,
   "generic",
   "none",
   {
     module_open,
     module_close
   }
};

EVAS_MODULE_DEFINE(EVAS_MODULE_TYPE_IMAGE_LOADER, image_loader, generic);

#ifndef EVAS_STATIC_BUILD_GENERIC
EVAS_EINA_MODULE_DEFINE(image_loader, generic);
#endif
