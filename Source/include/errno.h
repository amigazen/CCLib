/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

#ifndef ERRNO_H
#define ERRNO_H 1

/*
 * errno - CClib error codes.
 *
 * Every thread has its own errno.  __errno() is part of the CRT and returns
 * the address of the one that belongs to the calling task; for the main
 * program that is the variable errno defined there.  Code compiled with
 * "extern int errno" still links, but sees main's variable in every thread.
 *
 * Being a macro, the name can no longer be used for a structure member.
 */

#if defined(__SASC)
int * __stdargs __errno(void);
#else
int *__errno(void);
#endif

#define errno (*__errno())

/* no such file or directory */
#define ENOENT 1
/* invalid file handle passed to close() */
#define EBADF 2
/* not enough memory to allocate another file handle */
#define ENOMEM 3
/* file already exists */
#define EEXIST 4
/* invalid argument */
#define EINVAL 5
/* no file handles left */
#define EMFILE 6
/* not a console device (should never occur) */
#define ENOTTY 7
/* permission denied, or file is protected */
#define EACCES 8
/* math errors (not used by library) */
#define ERANGE 9
#define EDOM 10
#define EINTR 11
/* Resource busy (pthread mutex/cond/sem) */
#define EBUSY 12
/* Try again / would block */
#define EAGAIN 13
/* No such process / thread */
#define ESRCH 14
/* Resource deadlock would occur */
#define EDEADLK 15
/* Connection timed out / timed wait expired */
#define ETIMEDOUT 16
/* Function not implemented */
#define ENOSYS 17
/* Operation not permitted */
#define EPERM 18
/* Value too large for defined data type */
#define EOVERFLOW 19
/* Illegal byte sequence (multibyte) */
#define EILSEQ 20
/* dos.library errors, translated from IoErr() */
/* No space left on device */
#define ENOSPC 21
/* Not a directory */
#define ENOTDIR 22
/* Is a directory */
#define EISDIR 23
/* Directory not empty */
#define ENOTEMPTY 24
/* Rename across volumes */
#define EXDEV 25
/* Volume is write protected */
#define EROFS 26
/* I/O error, or a dos.library error with no closer match */
#define EIO 27
/* Path or file name too long */
#define ENAMETOOLONG 28
/* Too many levels of links */
#define ELOOP 29
/* No such device */
#define ENODEV 30

#endif
