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

/* The job's processes, as process IDs; NULL when there are none. Needs the lock. */
static JOBOBJECT_BASIC_PROCESS_ID_LIST *process_list(wj_job *j) {
    for (size_t room = 64;; room *= 2) {
        size_t size = sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST) + room * sizeof(ULONG_PTR);
        JOBOBJECT_BASIC_PROCESS_ID_LIST *list = (JOBOBJECT_BASIC_PROCESS_ID_LIST *)calloc(1, size);
        if (list == NULL || j->closed) { free(list); return NULL; }
        int complete = QueryInformationJobObject(j->handle, JobObjectBasicProcessIdList, list, (DWORD)size, NULL);
        if (complete && list->NumberOfProcessIdsInList > 0) return list;
        DWORD error = GetLastError();
        free(list);
        if (complete || error != ERROR_MORE_DATA || room > 65536) return NULL;
    }
}

void wj_job_terminate(wj_job *j, unsigned int exit_code) {
    EnterCriticalSection(&j->lock);
    JOBOBJECT_BASIC_PROCESS_ID_LIST *list = process_list(j);
    if (list != NULL) {
        size_t count = list->NumberOfProcessIdsInList;
        HANDLE *ending = (HANDLE *)realloc(j->ending, (j->ending_count + count) * sizeof(HANDLE));
        if (ending != NULL) {
            j->ending = ending;
            for (size_t i = 0; i < count; i++) {
                HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)list->ProcessIdList[i]);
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
        EnterCriticalSection(&j->lock);
        while (j->ending_count > 0) {
            HANDLE h = j->ending[--j->ending_count];
            if (WaitForSingleObject(h, 0) == WAIT_TIMEOUT) {
                LeaveCriticalSection(&j->lock);
                *process = h;
                return 1;
            }
            CloseHandle(h);
        }
        JOBOBJECT_BASIC_PROCESS_ID_LIST *list = process_list(j);
        LeaveCriticalSection(&j->lock);
        if (list == NULL) return 0;
        int through = 0;
        for (DWORD i = 0; i < list->NumberOfProcessIdsInList && *process == NULL; i++) {
            HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                   (DWORD)list->ProcessIdList[i]);
            if (h == NULL) continue;
            if (WaitForSingleObject(h, 0) != WAIT_TIMEOUT) through = 1;
            /* Between the list and the handle the number can have passed to a
             * stranger, whose end would tell us nothing. */
            else if (wj_job_contains(j, h)) *process = h;
            if (*process == NULL) CloseHandle(h);
        }
        free(list);
        if (*process != NULL) return 1;
        if (!through) return -1;
        SwitchToThread(); /* the list follows in a moment */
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
