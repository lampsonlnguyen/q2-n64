/* SPDX-License-Identifier: GPL-2.0-or-later
 * On a crash, print where (pc, ra and the stack's likely return addresses) to stderr,
 * which Q2 Pod's card-app launcher logs, so a report from a Q2 can be symbolised. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

extern char __executable_start[], etext[];

static void on_crash(int sig, siginfo_t *info, void *context) {
    ucontext_t *uc = context;
    char line[160];
#if defined(__mips__)
    unsigned long pc = (unsigned long)uc->uc_mcontext.pc;
    unsigned long ra = (unsigned long)uc->uc_mcontext.gregs[31];
    unsigned long *sp = (unsigned long *)(unsigned long)uc->uc_mcontext.gregs[29];
#else
    unsigned long pc = 0, ra = 0, *sp = 0;
    (void)uc;
#endif
    int n = snprintf(line, sizeof line, "q2-n64: signal %d at pc %08lx ra %08lx addr %p\n", sig, pc, ra,
                     info ? info->si_addr : 0);
    (void)!write(2, line, (size_t)n);
    if (sp) {
        for (int i = 0, shown = 0; i < 256 && shown < 16; ++i) {
            unsigned long v = sp[i];
            if (v >= (unsigned long)__executable_start && v < (unsigned long)etext) {
                n = snprintf(line, sizeof line, "  stack %08lx\n", v);
                (void)!write(2, line, (size_t)n);
                ++shown;
            }
        }
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

__attribute__((constructor(101))) static void install_crash_handler(void) {
    static char alt_stack[16384];
    stack_t ss = {.ss_sp = alt_stack, .ss_size = sizeof alt_stack, .ss_flags = 0};
    sigaltstack(&ss, NULL);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_crash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
}
