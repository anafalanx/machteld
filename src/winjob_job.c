/*
 * winjob_job.c -- Windows Job Object wrapper.
 * The kernel container machteld supervises processes through: die-with-parent
 * (KILL_ON_JOB_CLOSE), whole-tree kill (Terminate), resource caps, accounting.
 */
#include "winjob.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>

struct wj_job {
    HANDLE handle;
    int    closed;
    /* Windows takes all limits of a job in one write, and each write replaces
     * the one before. So every function below that sets a limit changes this copy
     * and writes it whole: none can undo what another one set. */
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;
    CRITICAL_SECTION lock;
};

static int write_limits(wj_job *j, const char **err) {
    EnterCriticalSection(&j->lock);
    int ok = !j->closed && SetInformationJobObject(j->handle, JobObjectExtendedLimitInformation,
                                                   &j->limits, sizeof(j->limits));
    LeaveCriticalSection(&j->lock);
    if (!ok) *err = "Windows did not accept the limits of the job";
    return ok ? 0 : -1;
}

wj_job *wj_job_new(const char **err) {
    wj_job *j = (wj_job *)calloc(1, sizeof(*j));
    if (j == NULL) { *err = "out of memory"; return NULL; }
    j->handle = CreateJobObjectW(NULL, NULL); /* NULL attrs => non-inheritable handle */
    if (j->handle == NULL) {
        free(j);
        *err = "CreateJobObject failed";
        return NULL;
    }
    InitializeCriticalSection(&j->lock);
    j->limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (write_limits(j, err) != 0) {
        wj_job_free(j);
        return NULL;
    }
    return j;
}

int wj_job_set_limits(wj_job *j, unsigned long long memory_bytes, unsigned long long cpu_100ns,
                      const char **err) {
    JOBOBJECT_BASIC_LIMIT_INFORMATION *basic = &j->limits.BasicLimitInformation;
    if (memory_bytes) {
        basic->LimitFlags |= JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        j->limits.ProcessMemoryLimit = (SIZE_T)memory_bytes;
    }
    if (cpu_100ns) {
        basic->LimitFlags |= JOB_OBJECT_LIMIT_PROCESS_TIME;
        basic->PerProcessUserTimeLimit.QuadPart = (LONGLONG)cpu_100ns;
    }
    return write_limits(j, err);
}

int wj_job_allow_breakaway(wj_job *j, const char **err) {
    j->limits.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_BREAKAWAY_OK;
    return write_limits(j, err);
}

void wj_job_terminate(wj_job *j, unsigned int exit_code) {
    EnterCriticalSection(&j->lock);
    int ended = j->closed || TerminateJobObject(j->handle, (UINT)exit_code);
    LeaveCriticalSection(&j->lock);
    /* Should Windows refuse, closing the last handle ends them all the same. */
    if (!ended) wj_job_close(j);
}

int wj_job_active(wj_job *j, unsigned int *active, const char **err) {
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info = {0};
    EnterCriticalSection(&j->lock);
    int ok = !j->closed && QueryInformationJobObject(j->handle, JobObjectBasicAccountingInformation,
                                                     &info, sizeof(info), NULL);
    LeaveCriticalSection(&j->lock);
    if (!ok) { *err = "cannot ask Windows about the job"; return -1; }
    *active = (unsigned int)info.ActiveProcesses;
    return 0;
}

void wj_job_close(wj_job *j) {
    EnterCriticalSection(&j->lock);
    if (!j->closed) {
        j->closed = 1;
        CloseHandle(j->handle);
    }
    LeaveCriticalSection(&j->lock);
}

void wj_job_free(wj_job *j) {
    if (j == NULL) {
        return;
    }
    wj_job_close(j);
    DeleteCriticalSection(&j->lock);
    free(j);
}

void *wj_job_handle(wj_job *j) {
    EnterCriticalSection(&j->lock);
    void *h = j->closed ? NULL : (void *)j->handle;
    LeaveCriticalSection(&j->lock);
    return h;
}

int wj_job_contains(wj_job *job, void *process_handle) {
    BOOL member = FALSE;
    EnterCriticalSection(&job->lock);
    if (job->closed || !IsProcessInJob((HANDLE)process_handle, job->handle, &member)) member = FALSE;
    LeaveCriticalSection(&job->lock);
    return member != FALSE;
}
