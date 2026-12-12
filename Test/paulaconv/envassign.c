/* envassign: assign ENV: to RAM: when it is missing (bare boot, no C:).
   Requesters are off while probing, or Lock("ENV:") asks for the volume. */
#include <exec/exec.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <proto/exec.h>
#include <proto/dos.h>

int main(void)
{
  struct Process *me = (struct Process *) FindTask(NULL);
  APTR window = me->pr_WindowPtr;
  BPTR lock;
  int rc = 0;

  me->pr_WindowPtr = (APTR) -1;
  lock = Lock("ENV:", SHARED_LOCK);
  if (lock)
    UnLock(lock);
  else {
    lock = Lock("RAM:", SHARED_LOCK);
    if (!lock || !AssignLock("ENV", lock)) {
      if (lock)
        UnLock(lock);
      rc = 20;
    }
  }
  me->pr_WindowPtr = window;
  return rc;
}
