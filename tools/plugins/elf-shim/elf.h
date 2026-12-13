/*
 * Minimal <elf.h> for hosts whose SDK has none (macOS): the standard ELF
 * constants package.c's executable-header check names. Values are the
 * usual ELF ones; Linux builds use the system header and never see this.
 */
#pragma once

#define ET_EXEC 2
#define EM_MIPS 8
#define EV_CURRENT 1
#define PT_LOAD 1
#define PT_DYNAMIC 2
#define PT_INTERP 3
#define PF_X 1
