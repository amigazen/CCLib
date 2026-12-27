/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * cc_internal.h - private ABI structures for cclib.library
 *
 * Layout matches historic V3 iolib.h / stdio.h / stdlist.h / heapmem.h so
 * CRT and apps that touch tc_UserData remain compatible. Library TUs must
 * not include SAS/C libc headers.
 */

#ifndef CCLIB_PRIVATE_CC_INTERNAL_H
#define CCLIB_PRIVATE_CC_INTERNAL_H

#include <exec/types.h>
#include <exec/tasks.h>
#include <exec/memory.h>
#include <exec/semaphores.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <workbench/startup.h>

/* errno values (historic CClib) */
#define CC_ENOENT  1
#define CC_EBADF   2
#define CC_ENOMEM  3
#define CC_EEXIST  4
#define CC_EINVAL  5
#define CC_EMFILE  6
#define CC_ENOTTY  7
#define CC_EACCES  8
#define CC_ERANGE  9
#define CC_EDOM    10
#define CC_EINTR   11
#define CC_EBUSY   12
#define CC_EAGAIN  13
#define CC_ESRCH   14
#define CC_EDEADLK 15
#define CC_ETIMEDOUT 16
#define CC_ENOSYS  17
#define CC_EPERM   18
#define CC_EOVERFLOW 19
#define CC_EILSEQ  20
/* IoErr() translations; keep in step with <errno.h> and strerror(). */
#define CC_ENOSPC  21
#define CC_ENOTDIR 22
#define CC_EISDIR  23
#define CC_ENOTEMPTY 24
#define CC_EXDEV   25
#define CC_EROFS   26
#define CC_EIO     27
#define CC_ENAMETOOLONG 28
#define CC_ELOOP   29
#define CC_ENODEV  30

/* fcntl open flags */
#define CC_O_RDONLY  0
#define CC_O_WRONLY  1
#define CC_O_RDWR    (1<<1)
#define CC_O_CREAT   (1<<8)
#define CC_O_TRUNC   (1<<9)
#define CC_O_EXCL    (1<<10)
#define CC_O_APPEND  (1<<11)
#define CC_O_CONRAW  (1<<14)
#define CC_O_STDIO   (1<<15)

#define CC_BUFSIZ    1024L
/*
 * FILE._buflen is a public short, so a stream buffer cannot be larger than
 * this.  setvbuf() clamps to it: the length used for FreeMem must be the
 * length that was allocated.
 */
#define CC_VBUF_MAX  32760UL
/* Lazy FILE buffer (getbuff).  Public BUFSIZ stays 1024 for setbuf(). */
#define CC_STDIO_BUFSIZE 8192L
#define CC_EOF       (-1)
#define CC_SEEK_SET  0L
#define CC_SEEK_CUR  1L
#define CC_SEEK_END  2L

#define CC_BUSY      (1<<0)
#define CC_ALLBUF    (1<<1)
#define CC_DIRTY     (1<<2)
#define CC_EOFBIT    (1<<3)
#define CC_IOERR     (1<<4)
#define CC_TEMP      (1<<5)

#define CC_IOFBF     1L
#define CC_IOLBF     2L
#define CC_IONBF     3L

#define CC_ST_DELETE   (1L<<0)
#define CC_ST_EXECUTE  (1L<<1)
#define CC_ST_WRITE    (1L<<2)
#define CC_ST_READ     (1L<<3)
#define CC_ST_ARCHIVE  (1L<<4)

#define CC_S_IFMT   0x16
#define CC_S_IFDIR  0x04
#define CC_S_IFCHR  0x02
#define CC_S_IFBLK  0x06
#define CC_S_IFREG  0x10

typedef struct cc_node
{
	struct cc_node *prev;
	struct cc_node *next;
} cc_node;

typedef struct
{
	cc_node *first;
	cc_node *last;
	LONG length;
} cc_list;

typedef long cc_ALIGN;

typedef union cc_header
{
	struct
	{
		union cc_header *ptr;
		ULONG size;
	} s;
	cc_ALIGN x;
} cc_HEADER;

typedef struct
{
	APTR ptr;
	ULONG size;
} cc_LastFree;

typedef struct
{
	short tm_sec;
	short tm_min;
	short tm_hour;
	short tm_mday;
	short tm_mon;
	short tm_year;
	short tm_wday;
	short tm_yday;
	short tm_isdst;
	short tm_hsec;
} cc_tm;

typedef struct
{
	UWORD st_attr;
	LONG st_mtime;
	LONG st_size;
	UWORD st_mode;
	short st_nlink;
	LONG st_atime;
	LONG st_ctime;
} cc_stat;

/*
 * Historic FILE / FileDesc field prefixes match libraries/cclib.h.
 * Private fields live after those (not part of the public typedef).
 *
 * FILE* and DIR* are object addresses, resolved by list membership and magic
 * (cc_file_enter, cc_dir_from_list) before any OS resource is touched.
 * A file descriptor is not an address: see cc_FdSlot.
 */
#define CC_FP_MAGIC   0x43434650UL /* 'CCFP' */
#define CC_FD_MAGIC   0x43434644UL /* 'CCFD' */
#define CC_FP_POISON  0xDEADF11EUL
#define CC_FD_POISON  0xDEADF00DUL

/* Descriptor slots per program; open() sets EMFILE when they run out. */
#define CC_MAX_OPEN_FILES 256L

/*
 * A descriptor is (generation << 8) | slot.  close() advances the slot's
 * generation, so a descriptor kept after close() no longer matches and is
 * rejected instead of silently naming whichever file reused the slot.
 * Always non-negative; -1 stays the only failure value.
 *
 * Slots 0..2 are reserved for stdin/stdout/stderr and keep generation 0, so
 * write(2, ...) works and freopen(stdout) keeps descriptor 1.  open() never
 * hands them out.
 */
#define CC_FD_SLOT(fd)   ((fd) & 0xFFL)
#define CC_FD_GEN(fd)    (((ULONG)(fd)) >> 8)
#define CC_FD_GEN_MASK   0x007FFFFFUL
#define CC_FD_FIRST_FREE 3L

/*
 * Closed FILE and DIR blocks are parked here before FreeMem, so a pointer
 * used after fclose() finds a poisoned block rather than a new stream at
 * the same address.  The ring is bounded: a program that opens files all
 * day must not grow without limit, so the oldest block goes first.
 */
#define CC_QUARANTINE 64L

/* Memory class tags (documentation / future grant-ready seams). */
#define CC_MEM_PRIVATE_HEAP   1
#define CC_MEM_STDIO_BUF      2
#define CC_MEM_CTRL_BLOCK     3
#define CC_MEM_IPC            4
#define CC_MEM_SCRATCH        5

typedef struct
{
	LONG _unit;
	char *_bp;
	char *_bend;
	char *_buff;
	char _flags;
	char _bytbuf;
	short _buflen;
	char *_tmpname;
	ULONG magic;
	/* Calls currently holding this block (guards against early FreeMem). */
	UWORD pins;
	UWORD sweep; /* last cc_flush_all pass that visited this stream */
	/* Serialises threads on one stream; unused until a thread exists. */
	struct SignalSemaphore lock;
} cc_FILE;

typedef struct
{
	BPTR fh;
	short mode;
	/* Descriptor slots naming this BPTR (2 when ErrorOutput()==Output()). */
	UWORD refs;
	ULONG magic;
	/* I/O calls in progress; Close() waits for the last one. */
	UWORD pins;
	UWORD pad;
	/* Keeps seek+write (O_APPEND) and seek+tell pairs together. */
	struct SignalSemaphore io_lock;
} cc_FileDesc;

typedef struct
{
	cc_FileDesc *desc;
	ULONG gen;
} cc_FdSlot;

typedef struct
{
	APTR mem;
	ULONG size;
	UWORD *pins; /* NULL, or a counter that must be 0 before FreeMem */
} cc_QuarEnt;

/* Program-wide tables, owned by the root session. */
typedef struct
{
	cc_FdSlot slot[CC_MAX_OPEN_FILES];
	cc_QuarEnt quar[CC_QUARANTINE];
	LONG qnext;
} cc_SessTab;

typedef struct
{
	cc_node n;
	LONG size;
} cc_MemBlk;

typedef struct
{
	struct WBStartup startup;
	struct WBArg arg;
	struct Process *pid;
} cc_Child;

typedef void __stdargs (*cc_ABORT_FUNC)(LONG);

#define CC_GETENV_BUFLEN 256L
#define CC_SCDIR_PATHLEN 256L

#define CC_UD_MAGIC 0x43435544UL /* 'CCUD' */

/*
 * One of these exists per task.  The first task of a program owns the root
 * session (ud->root == ud).  A thread made by ccpthread.lib joins it: its own
 * block has ud->root pointing at the root.
 *
 * Shared, read and written through ud->root under cc_lock():
 *   heap (RAM, heap_pool, lastfree), OpenFiles, StreamFiles, open_dirs,
 *   stdin_p/stdout_p/stderr_p, tab.
 * Private to each task: errno, abort_func, Children and exeport (a reply
 * port's signal belongs to one task), scdir, getenv, tm, strtok state,
 * locale, current directory.
 */
typedef struct cc_ud
{
	APTR old_ud;
	struct Task *parent;
	cc_list RAM;
	cc_HEADER base;
	cc_HEADER *allocp;
	LONG *blocksize;
	cc_LastFree lastfree;
	cc_list OpenFiles;
	cc_list StreamFiles;
	cc_FILE **stdout_p;
	cc_FILE **stdin_p;
	cc_FILE **stderr_p;
	APTR scnfp;
	int *errno_p;
	cc_ABORT_FUNC abort_func;
	APTR wbmsg;
	short _argc;
	short _arg_len;
	char **_argv;
	char *_arg_lin;
	char *scanpoint;
	char *tempname;
	short scnlast;
	cc_tm tm;
	LONG start;
	char buffer[80];
	APTR scdir_mem;
	APTR getenv_mem;
	struct MsgPort *exeport;
	cc_list Children;
	APTR mathbase;
	/* NDK 3.2R4 session heap pool (CreatePool); past public task_UserData ABI. */
	APTR heap_pool;
	/*
	 * POSIX locale session (Wave 0).  locale == NULL means "C".
	 * Opaque APTR avoids forcing locale.library includes on every module;
	 * cc_locale.c treats it as struct Locale *.
	 */
	APTR locale;
	ULONG lc_mask;
	char locale_name[32];
	/* POSIX rand/srand seed (default 1). */
	ULONG rand_seed;
	/* Head of open DIR list (dirent.c); cleared in ClearSTDIO. */
	APTR open_dirs;
	/*
	 * Opaque pthread / TLS context for static ccpthread.lib.
	 * thr_teardown(thr_ctx) runs from ClearSTDIO when both are set.
	 * Use __stdargs so the library call matches the static-lib callee.
	 */
	APTR thr_ctx;
	void __stdargs (*thr_teardown)(APTR);
	/* Per-session ClearSTDIO re-entry latch (not library-global). */
	LONG clearing;
	/* CC_PANIC_ABORT (default) or CC_PANIC_HOOK — private/cc_panic.h.
	 * Kept at end so earlier session fields (thr_ctx, …) stay stable.
	 */
	short panic_mode;
	short panic_pad;
	/* CRT backtrace: set by cc_trace_init.  cc_panic calls this
	 * before abort_func so a returning test hook still prints.
	 */
	void (*trace_dump)(void);

	/*
	 * tc_UserData belongs to the application as much as to us, so its
	 * value is only believed when magic and self match and parent is the
	 * running task (cc_get_ud).
	 */
	ULONG magic;
	struct cc_ud *self;
	struct cc_ud *root;
	struct cc_ud *sess_next; /* library-wide list, changed under Forbid() */
	/* Stack bounds: tell a live task from a new one at the same address. */
	APTR sp_lower;
	APTR sp_upper;
	/* A FILE* call hit a stale fd while the stream was locked; panic
	 * once the lock is gone.
	 */
	short late_panic;
	short sess_pad;
	/* chdir(): the directory lock we started with is not ours to UnLock. */
	LONG cwd_changed;
	BPTR cwd_orig;
	BPTR cwd_ours;

	/* Root session only. */
	LONG users;     /* tasks using this root, itself included */
	LONG threaded;  /* set by the first join, never cleared */
	struct SignalSemaphore lock;
	cc_SessTab *tab;
	UWORD sweep;
	UWORD root_pad;
} cc_task_UserData;

/* div()/ldiv() result (ISO C layout; filled via LVO result pointer). */
typedef struct
{
	int quot;
	int rem;
} cc_div_t;

/* Opaque DIR payload (also exposed as DIR in <dirent.h>). */
#define CC_DIR_MAGIC  0x43434449UL /* 'CCDI' */
#define CC_DIR_POISON 0xDEADD112UL
#define CC_PATH_MAX   1024L

typedef struct cc_DIR
{
	struct cc_DIR *next;
	ULONG magic;
	BPTR lock;
	struct FileInfoBlock *fib;
	LONG at_entry; /* 0 = need Examine; 1 = ExNext loop */
	char d_name[108];
} cc_DIR;

/* LC_* bit masks for ud->lc_mask (match <locale.h> category values). */
#define CC_LC_COLLATE  0x0001UL
#define CC_LC_CTYPE    0x0002UL
#define CC_LC_MONETARY 0x0004UL
#define CC_LC_NUMERIC  0x0008UL
#define CC_LC_TIME     0x0010UL
#define CC_LC_MESSAGES 0x0020UL
#define CC_LC_ALL      0x003FUL

/* Default heap quantum: 256 * 8 = 2048 bytes when *blocksize == 0 */
#define CC_DEFAULT_BLOCKSIZE 256L

/* Per-session malloc pool puddle / threshold (exec CreatePool). */
#define CC_HEAP_PUDDLE  8192UL
#define CC_HEAP_THRESH  4096UL

extern struct Library *CCLibBase;
extern struct ExecBase *SysBase;
extern struct DosLibrary *DOSBase;
extern struct Library *UtilityBase;
extern APTR SegList;

/*
 * Opened on first use by whichever task needs them, then kept until
 * expunge.  Opening and closing them per call let one program close the
 * base another was using.
 */
void cc_locale_close_lib(void);

/* Shared ctype table exported via SetupSTDIO's type pointer ("C" locale). */
extern UBYTE cc_ctype_tab[257];

/*
 * All four AmigaDOS break signals: what SignalBreak() may assert and what
 * kill() sends a child.
 */
#define CC_BREAK_MASK \
	(SIGBREAKF_CTRL_C | SIGBREAKF_CTRL_D | SIGBREAKF_CTRL_E | SIGBREAKF_CTRL_F)

/*
 * The one that ends the program.  Ctrl-D, E and F have other established
 * uses (Ctrl-D stops a script, Ctrl-F raises a commodity) and stay pending
 * for the application.
 */
#define CC_BREAK_ABORT SIGBREAKF_CTRL_C

/*
 * This task's session, or NULL.  Never polls Ctrl-C.  Falls back to the
 * library's own session list when the application has replaced tc_UserData.
 */
cc_task_UserData *cc_get_ud(void);
/* True if p is a live session block, whoever owns it. */
LONG cc_ud_valid(APTR p);
void cc_session_add(cc_task_UserData *ud);
void cc_session_remove(cc_task_UserData *ud);

/*
 * Root session lock.  A no-op while the program has a single task.  The
 * answer cannot change between cc_lock and cc_unlock, because the first
 * thread can only join while that single task waits in pthread_create().
 *
 * Order: stream lock, then session lock.  Never hold either across
 * cc_panic() or cc_check_break(): both may end the task.
 */
void cc_lock(cc_task_UserData *ud);
void cc_unlock(cc_task_UserData *ud);

void cc_set_errno(LONG err);
LONG cc_get_errno(void);
/* dos.library error code -> errno value. */
LONG cc_errno_from_ioerr(LONG ioerr);
/*
 * Record a failed dos.library call.  Pass IoErr() taken straight after the
 * call, before any UnLock/Close; IoErr() is put back for the caller.
 */
void cc_fail_io(LONG ioerr);

/*
 * Break poll.  Watches CC_BREAK_ABORT, clears it and calls
 * ud->abort_func(20) when armed; when abort_func is NULL the bit stays set.
 *
 * Only LVOs that do I/O or wait may call this.  A string or heap function
 * is called from places that must not be left half way: under Forbid(),
 * holding a system semaphore, inside a hook.
 *
 * After Wait(...|CC_BREAK_ABORT) the bit is already cleared - call
 * cc_raise_ctrl_c() instead of cc_check_break().
 */
ULONG cc_poll_break(void);
void cc_check_break(void);
void cc_raise_ctrl_c(void);

/*
 * Panic: invalid capability / programming error.  Writes a console
 * message, sets IoErr (Shell Result2 / WHY), then:
 *   CC_PANIC_ABORT (default): ud->abort_func if armed, else ClearSTDIO+Exit
 *   CC_PANIC_HOOK: abort_func if armed; never Exit from the library
 * Forged-handle detection runs either way.  If the hook returns, the
 * caller must still fail the LVO (errno already set).
 *
 * Primary RC is the Exit() code from abort_func/CRT - never SetVar("RC")
 * or SetVar("Result2") from a still-running RunCommand (CLI deadlock).
 *
 * The library-global panic latch is cleared before abort_func/Exit so a
 * shared cclib.library image is not left poisoned for the next client.
 */
void cc_panic(LONG code);

/*
 * True if n is linked on list.  Constant time: a linked node is the one its
 * predecessor (or the list head) points at.  Reads n, so the caller must
 * have checked that its address is aligned and mapped.
 */
LONG cc_node_linked(cc_list *list, cc_node *n);

/* Park a dead block; frees the oldest one.  Session lock held. */
void cc_quarantine(cc_task_UserData *root, APTR mem, ULONG size, UWORD *pins);

/* ---- file descriptors (io.c) --------------------------------------- */

/* Session lock held.  New descriptor object with no slot yet. */
cc_FileDesc *cc_fd_new(cc_task_UserData *root, BPTR fh, short mode);
/* Session lock held.  Give desc a slot (want, or any free one); -1 if full. */
LONG cc_fd_bind(cc_task_UserData *root, cc_FileDesc *desc, LONG want);
/*
 * Resolve and pin a descriptor for one I/O call.  -1, and 0..2 when not
 * open, are EBADF.  Anything else that does not match is a stale or invented
 * descriptor: EBADF plus panic, or ud->late_panic when quiet.
 */
cc_FileDesc *cc_fd_enter(cc_task_UserData *ud, LONG fd, LONG quiet);
void cc_fd_leave(cc_task_UserData *ud, cc_FileDesc *desc);

/* Bodies of open/close/read/write/lseek/isatty without the break poll. */
LONG cc_open_fd(cc_task_UserData *ud, STRPTR name, ULONG flags, LONG want);
LONG cc_close_fd(cc_task_UserData *ud, LONG fd, LONG quiet);
LONG cc_read_fd(cc_task_UserData *ud, LONG fd, APTR buf, LONG len, LONG quiet);
LONG cc_write_fd(cc_task_UserData *ud, LONG fd, APTR buf, LONG len, LONG quiet);
LONG cc_seek_fd(cc_task_UserData *ud, LONG fd, LONG offset, ULONG whence,
	LONG quiet);
LONG cc_isatty_fd(cc_task_UserData *ud, LONG fd, LONG quiet);

/* Undo chdir() when the session ends. */
void cc_restore_cwd(cc_task_UserData *ud);

/* ---- streams (stdio.c) --------------------------------------------- */

/*
 * Resolve a FILE* and lock it.  NULL -> EINVAL.  Forged or closed -> EBADF
 * and panic.  cc_file_leave() runs any panic deferred while it was locked.
 */
cc_FILE *cc_file_enter(cc_task_UserData *ud, APTR stream);
void cc_file_leave(cc_task_UserData *ud, cc_FILE *fp);
/* Session lock held.  Unopened stream linked on StreamFiles, or NULL. */
cc_FILE *cc_file_new(cc_task_UserData *root);
/* Entered stream: one character. */
LONG cc_getc_fp(cc_task_UserData *ud, cc_FILE *fp);
LONG cc_ungetc_fp(cc_FILE *fp, LONG c);
LONG cc_putc_fp(cc_task_UserData *ud, cc_FILE *fp, LONG c);
/*
 * Flush every dirty stream of the program.  try != 0 skips streams another
 * thread has locked (it may be blocked reading a console).
 */
LONG cc_flush_all(cc_task_UserData *ud, LONG try);
/* Close every stream and descriptor of the program. */
void cc_close_all(cc_task_UserData *ud);
/* Program-wide stdin/stdout/stderr as they are now (NULL if closed). */
#define CC_STD_IN  0
#define CC_STD_OUT 1
#define CC_STD_ERR 2
cc_FILE *cc_std_stream(cc_task_UserData *ud, LONG which);

/* DIR* -> block if on open_dirs, else EBADF (and panic unless NULL). */
cc_DIR *cc_dir_from_list(cc_task_UserData *ud, APTR dirp);

/* malloc() pointer -> its MemBlk, or NULL.  Session lock held. */
cc_MemBlk *cc_blk_from_malloc_ptr(cc_task_UserData *ud, APTR ptr);

/*
 * C string / buffer validation.  NULL is a sentinel: the LVO sets EINVAL and
 * does not call these.  Running into an address where no memory answers is a
 * programming error: EINVAL + panic, result 0.  Length is not limited.
 *
 * cc_addr_readable also accepts Kickstart ROM and expansion board space
 * (graphics card memory), which TypeOfMem() does not know about.
 */
LONG cc_addr_readable(APTR p);
/* Length of s, at most max; -1 if it runs into unmapped memory.  Silent. */
LONG cc_str_measure(STRPTR s, ULONG max);
LONG cc_str_mapped(STRPTR s);
LONG cc_str_arg(STRPTR s);
/* As cc_str_arg, for functions that read at most n bytes of s. */
LONG cc_strn_arg(STRPTR s, ULONG n);
/* First and last byte readable; silent, for use under a stream lock. */
LONG cc_buf_ok(APTR p, ULONG n);
LONG cc_buf_mapped(APTR p, ULONG n);
LONG cc_buf_arg(APTR p, ULONG n);

/*
 * Locale / character helpers (Wave 0).  Today behave as "C" + utility;
 * when ud->locale is set (Wave 1+), case/collate route through locale.library.
 */
void cc_locale_init(cc_task_UserData *ud);
void cc_locale_clear(cc_task_UserData *ud);
LONG cc_toupper_ch(cc_task_UserData *ud, LONG c);
LONG cc_tolower_ch(cc_task_UserData *ud, LONG c);
LONG cc_str_casecmp(cc_task_UserData *ud, STRPTR s1, STRPTR s2);
LONG cc_str_ncasecmp(cc_task_UserData *ud, STRPTR s1, STRPTR s2, LONG n);
LONG cc_strcoll(cc_task_UserData *ud, STRPTR s1, STRPTR s2);

/* conv.c: exact arithmetic for strtod and printf */
LONG cc_big_mul(UWORD *big, LONG n, ULONG m, ULONG add);
ULONG cc_big_div(UWORD *big, LONG *np, ULONG d);

/*
 * Decimal text to a DOUBLE or, if single is set, a float at dest, for scanf.
 * Only CC_DEC_DIGITS digits count, and whether any after them is not 0.
 */
#define CC_DEC_DIGITS 40L
void cc_dec_store(STRPTR s, APTR dest, LONG single);

/* ctype classification: "C" table or locale.library Is* when LC_CTYPE. */
LONG cc_isalnum_ch(cc_task_UserData *ud, LONG c);
LONG cc_isalpha_ch(cc_task_UserData *ud, LONG c);
LONG cc_iscntrl_ch(cc_task_UserData *ud, LONG c);
LONG cc_isdigit_ch(cc_task_UserData *ud, LONG c);
LONG cc_isgraph_ch(cc_task_UserData *ud, LONG c);
LONG cc_islower_ch(cc_task_UserData *ud, LONG c);
LONG cc_isprint_ch(cc_task_UserData *ud, LONG c);
LONG cc_ispunct_ch(cc_task_UserData *ud, LONG c);
LONG cc_isspace_ch(cc_task_UserData *ud, LONG c);
LONG cc_isupper_ch(cc_task_UserData *ud, LONG c);
LONG cc_isxdigit_ch(cc_task_UserData *ud, LONG c);
LONG cc_isblank_ch(cc_task_UserData *ud, LONG c);
LONG cc_isascii_ch(LONG c);

/*
 * Locale-aware strftime via locale.library/FormatDate when LC_TIME is
 * active.  Returns 1 if the locale path was used (*out_len is the result
 * length, or 0 on truncation).  Returns 0 to fall back to Pure C.
 */
LONG cc_strftime_locale(cc_task_UserData *ud, STRPTR s, ULONG maxsize,
	STRPTR format, APTR tm, ULONG *out_len);

#endif /* CCLIB_PRIVATE_CC_INTERNAL_H */
