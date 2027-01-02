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
    /* Windows takes a process off the job's list when it begins to end. It still
     * has its files open then, and its program cannot be deleted. These are the
     * processes that wj_job_terminate ended and that may not be through yet. */
    HANDLE *ending;
    size_t  ending_count;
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

/* The numbers of the processes in the job: 1 and a list to free, 0 when there are
 * none, -1 when Windows or the memory fails us. Needs the lock. */
static int process_list(wj_job *j, JOBOBJECT_BASIC_PROCESS_ID_LIST **list) {
    *list = NULL;
    for (size_t room = 64; !j->closed; room *= 2) {
        size_t size = sizeof(**list) + room * sizeof(ULONG_PTR);
        JOBOBJECT_BASIC_PROCESS_ID_LIST *ids = (JOBOBJECT_BASIC_PROCESS_ID_LIST *)calloc(1, size);
        if (ids == NULL) return -1;
        if (QueryInformationJobObject(j->handle, JobObjectBasicProcessIdList, ids, (DWORD)size, NULL)) {
            if (ids->NumberOfProcessIdsInList > 0) { *list = ids; return 1; }
            free(ids);
            return 0;
        }
        DWORD error = GetLastError();
        free(ids);
        if (error != ERROR_MORE_DATA || room > 65536) return -1;
    }
    return 0;
}

/* A process of the job by its number; NULL when it cannot be opened. Between the
 * list and the handle the number can have passed to a stranger, for whose end
 * nobody should wait: such a one is not returned either. */
static HANDLE job_process(wj_job *j, ULONG_PTR pid, int *ended) {
    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (h == NULL) return NULL;
    *ended = WaitForSingleObject(h, 0) != WAIT_TIMEOUT;
    if (!*ended && wj_job_contains(j, h)) return h;
    CloseHandle(h);
    return NULL;
}

void wj_job_terminate(wj_job *j, unsigned int exit_code) {
    JOBOBJECT_BASIC_PROCESS_ID_LIST *list;
    EnterCriticalSection(&j->lock);
    if (process_list(j, &list) > 0) {
        size_t count = list->NumberOfProcessIdsInList;
        HANDLE *ending = (HANDLE *)realloc(j->ending, (j->ending_count + count) * sizeof(HANDLE));
        if (ending != NULL) {
            j->ending = ending;
            for (size_t i = 0; i < count; i++) {
                int ended;
                HANDLE h = job_process(j, list->ProcessIdList[i], &ended);
                if (h != NULL) j->ending[j->ending_count++] = h;
            }
        }
        free(list);
    }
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

int wj_job_member(wj_job *j, void **process) {
    *process = NULL;
    for (int attempt = 0; attempt < 100; attempt++) {
        JOBOBJECT_BASIC_PROCESS_ID_LIST *list;
        int ended = 0;
        EnterCriticalSection(&j->lock);
        while (*process == NULL && j->ending_count > 0) {
            HANDLE h = j->ending[--j->ending_count];
            if (WaitForSingleObject(h, 0) == WAIT_TIMEOUT) *process = h;
            else CloseHandle(h);
        }
        int known = *process != NULL ? 0 : process_list(j, &list);
        LeaveCriticalSection(&j->lock);
        if (*process != NULL) return 1;
        if (known <= 0) return known;
        for (DWORD i = 0; i < list->NumberOfProcessIdsInList && *process == NULL; i++) {
            int this_one = 0;
            *process = job_process(j, list->ProcessIdList[i], &this_one);
            ended |= this_one;
        }
        free(list);
        if (*process != NULL) return 1;
        if (!ended) return -1;
        SwitchToThread(); /* it ended by itself, and the list follows in a moment */
    }
    return -1;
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
    while (j->ending_count > 0) CloseHandle(j->ending[--j->ending_count]);
    free(j->ending);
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
