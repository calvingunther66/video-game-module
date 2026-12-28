// newlib's malloc calls these around every use of the heap. Suspending the
// scheduler, as pvPortMalloc() does, keeps a task from being switched out
// while the heap is half changed. The SDK's own mutex can't do that job: a
// task that waits for it doesn't let one with a lower priority run.
#include <reent.h>
#include <FreeRTOS.h>
#include <task.h>

void __malloc_lock(struct _reent* reent) {
    (void)reent;
    vTaskSuspendAll();
}

void __malloc_unlock(struct _reent* reent) {
    (void)reent;
    xTaskResumeAll();
}
