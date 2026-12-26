/* SPDX-License-Identifier: MIT */
/*
 * The kernel functions that the display driver uses, for tests that run its
 * real sources with the real Windows headers (wdk_host.py).  Written from the
 * public documentation.
 *
 * One processor on virtual time.  Threads hand each other a baton, so that a
 * run is the same every time for the same seed.  Interrupts, DPCs and threads
 * of higher priority may come in at every call that is marked with Preempt().
 * Broken rules (IRQL, locks, leaks, use after the end) stop the test.
 */
#ifndef WDK_KERNEL_H
#define WDK_KERNEL_H

/* From the C library, whose headers do not go with the Windows ones. */
int printf(const char *format, ...);
int vsnprintf(char *text, size_t size, const char *format, va_list arguments);
void abort(void);
void exit(int code);
void *malloc(size_t size);
void *calloc(size_t count, size_t size);
void *aligned_alloc(size_t alignment, size_t size);
void free(void *memory);
typedef struct { __declspec(align(16)) char Opaque[128]; } HOST_OBJECT;
int pthread_mutex_init(HOST_OBJECT *mutex, const void *attributes);
int pthread_mutex_lock(HOST_OBJECT *mutex);
int pthread_mutex_unlock(HOST_OBJECT *mutex);
int pthread_cond_init(HOST_OBJECT *condition, const void *attributes);
int pthread_cond_wait(HOST_OBJECT *condition, HOST_OBJECT *mutex);
int pthread_cond_signal(HOST_OBJECT *condition);
int pthread_create(void **thread, const void *attributes, void *(*routine)(void *), void *context);
int pthread_join(void *thread, void **result);
void pthread_exit(void *result);

static const char *Where = "";
static char WhereText[200];
static void Fail(const char *file, int line, const char *what);
#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x))                                                                  \
      Fail(__FILE__, __LINE__, #x);                                            \
  } while (0)

#define DEVICE_LEVEL 9
#define US 10ull /* interrupt time */

/* The test supplies these. */
static BOOLEAN DevicesStep(VOID);    /* the hardware goes on; FALSE: idle */
static BOOLEAN DevicesInterrupt(VOID); /* at DEVICE_LEVEL if a line is up */
static ULONGLONG DevicesNext(VOID);  /* microseconds, 0 = nothing planned */
static VOID DevicesClock(ULONGLONG microseconds);
static VOID WindowsStep(VOID);       /* what other parts of Windows do */
static ULONGLONG WindowsNext(VOID);
static VOID PoolFreed(PVOID memory, SIZE_T size);
static VOID Others(VOID);
static VOID HighLevel(BOOLEAN ends); /* HIGH_LEVEL begins or ends */

static struct {
  KIRQL Irql;
  ULONGLONG Clock; /* microseconds */
  ULONG Spins;     /* spin locks that are held */
  ULONG Random;
  ULONG Chance;    /* 1 of so many calls is interrupted, 0 = none */
  LONG Pool, Files, Threads, Timers;
  ULONG Allocations, FailAt; /* the allocation that fails */
  ULONG Preemptions;
  ULONGLONG Asleep; /* until then the driver's threads get no processor */
  BOOLEAN Yields; /* a second thread may be stopped behind an open door */
} K;

__declspec(align(8)) UCHAR NtSharedData[0x1000]; /* KUSER_SHARED_DATA */

static ULONG Random(ULONG limit) {
  K.Random ^= K.Random << 13;
  K.Random ^= K.Random >> 17;
  K.Random ^= K.Random << 5;
  return K.Random % limit;
}
static VOID SetClock(ULONGLONG now) {
  CHECK(now >= K.Clock);
  K.Clock = now;
  *(volatile ULONGLONG *)(NtSharedData + 8) = now * US;
  DevicesClock(now);
}

/* ---- threads --------------------------------------------------------------- */

typedef struct THREAD {
  void *Id;
  PKSTART_ROUTINE Routine;
  PVOID Context;
  BOOLEAN Turn, Ended, Used;
  PVOID Waits;   /* event, thread or mutex */
  ULONGLONG Until; /* 0 = no limit */
  ULONG Critical;
  LONG References;
} THREAD;
#define THREADS 8
static THREAD Thread[THREADS]; /* 0 is the test */
static ULONG Self;
static HOST_OBJECT Baton, TurnChanged[THREADS]; /* wakes only the next one */

static VOID GiveTurn(ULONG to) {
  const ULONG from = Self;

  pthread_mutex_lock(&Baton);
  Thread[from].Turn = FALSE;
  Thread[to].Turn = TRUE;
  Self = to;
  pthread_cond_signal(&TurnChanged[to]);
  while (!Thread[from].Turn)
    pthread_cond_wait(&TurnChanged[from], &Baton);
  pthread_mutex_unlock(&Baton);
}
static void *ThreadMain(void *context) {
  THREAD *t = context;

  pthread_mutex_lock(&Baton);
  while (!t->Turn)
    pthread_cond_wait(&TurnChanged[t - Thread], &Baton);
  pthread_mutex_unlock(&Baton);
  t->Routine(t->Context);
  CHECK(FALSE && "a system thread must end itself");
  return NULL;
}
NTSTATUS PsTerminateSystemThread(NTSTATUS status) {
  CHECK(Self != 0 && K.Irql == 0 && Thread[Self].Critical == 0);
  pthread_mutex_lock(&Baton);
  Thread[Self].Ended = TRUE;
  Thread[Self].Turn = FALSE;
  Self = 0;
  Thread[0].Turn = TRUE;
  pthread_cond_signal(&TurnChanged[0]);
  pthread_mutex_unlock(&Baton);
  pthread_exit(NULL);
  return status;
}
NTSTATUS PsCreateSystemThread(PHANDLE Handle, ULONG Access,
                              POBJECT_ATTRIBUTES Attributes, HANDLE Process,
                              PCLIENT_ID Client, PKSTART_ROUTINE Routine,
                              PVOID Context) {
  CHECK(K.Irql == 0 && (Attributes->Attributes & OBJ_KERNEL_HANDLE) != 0);
  if (++K.Allocations == K.FailAt)
    return STATUS_INSUFFICIENT_RESOURCES;
  for (ULONG i = 1; i < THREADS; i++)
    if (!Thread[i].Used) {
      RtlZeroMemory(&Thread[i], sizeof(Thread[i]));
      Thread[i].Used = TRUE;
      Thread[i].Routine = Routine;
      Thread[i].Context = Context;
      Thread[i].References = 1; /* the handle */
      K.Threads++;
      *Handle = &Thread[i];
      CHECK(pthread_create(&Thread[i].Id, NULL, ThreadMain, &Thread[i]) == 0);
      return STATUS_SUCCESS;
    }
  CHECK(FALSE && "too many threads");
  return STATUS_UNSUCCESSFUL;
}
static VOID Unreference(THREAD *t) {
  if (--t->References != 0)
    return;
  CHECK(t->Ended);
  pthread_join(t->Id, NULL);
  t->Used = FALSE;
  K.Threads--;
}
static POBJECT_TYPE ThreadType;
POBJECT_TYPE *PsThreadType = &ThreadType;
NTSTATUS ObReferenceObjectByHandle(HANDLE Handle, ACCESS_MASK Access,
                                   POBJECT_TYPE Type, KPROCESSOR_MODE Mode,
                                   PVOID *Object,
                                   POBJECT_HANDLE_INFORMATION Information) {
  ((THREAD *)Handle)->References++;
  *Object = Handle;
  return STATUS_SUCCESS;
}
PKTHREAD KeGetCurrentThread(VOID) { return (PKTHREAD)&Thread[Self]; }
KPRIORITY KeSetPriorityThread(PKTHREAD T, KPRIORITY Priority) { return 8; }
VOID KeEnterCriticalRegion(VOID) { Thread[Self].Critical++; }
VOID KeLeaveCriticalRegion(VOID) {
  CHECK(Thread[Self].Critical-- != 0);
}

/* ---- interrupts, DPCs, timers ------------------------------------------------ */

KIRQL KeGetCurrentIrql(VOID) { return K.Irql; }
KIRQL KfRaiseIrql(KIRQL Irql) {
  const KIRQL old = K.Irql;

  CHECK(Irql >= old);
  K.Irql = Irql;
  if (Irql == HIGH_LEVEL && old != HIGH_LEVEL)
    HighLevel(FALSE);
  return old;
}
VOID KfLowerIrql(KIRQL Irql) {
  CHECK(Irql <= K.Irql && (Irql >= DISPATCH_LEVEL || K.Spins == 0));
  if (K.Irql == HIGH_LEVEL && Irql != HIGH_LEVEL)
    HighLevel(TRUE);
  K.Irql = Irql;
}

static PKDPC Dpcs[32];
/* A DPC may still run on another processor until KeFlushQueuedDpcs. */
static PKDPC Unflushed[32];
VOID KeInitializeDpc(PRKDPC Dpc, PKDEFERRED_ROUTINE Routine, PVOID Context) {
  RtlZeroMemory(Dpc, sizeof(*Dpc));
  Dpc->DeferredRoutine = Routine;
  Dpc->DeferredContext = Context;
}
BOOLEAN KeInsertQueueDpc(PRKDPC Dpc, PVOID A, PVOID B) {
  CHECK(Dpc->DeferredRoutine != NULL);
  for (ULONG i = 0; i < 32; i++)
    if (Dpcs[i] == Dpc)
      return FALSE;
  for (ULONG i = 0; i < 32; i++)
    if (Dpcs[i] == NULL) {
      Dpcs[i] = Dpc;
      for (ULONG u = 0; u < 32; u++)
        if (Unflushed[u] == Dpc || Unflushed[u] == NULL) {
          Unflushed[u] = Dpc;
          break;
        }
      return TRUE;
    }
  CHECK(FALSE && "too many DPCs");
  return FALSE;
}
BOOLEAN KeRemoveQueueDpc(PRKDPC Dpc) {
  for (ULONG i = 0; i < 32; i++)
    if (Dpcs[i] == Dpc) {
      Dpcs[i] = NULL;
      return TRUE;
    }
  return FALSE;
}
static BOOLEAN RunDpcs(VOID) {
  BOOLEAN any = FALSE;

  CHECK(K.Irql < DISPATCH_LEVEL);
  for (ULONG i = 0; i < 32; i++)
    if (Dpcs[i] != NULL) {
      const PKDPC dpc = Dpcs[i];
      const KIRQL old = K.Irql;

      Dpcs[i] = NULL;
      any = TRUE;
      K.Irql = DISPATCH_LEVEL;
      dpc->DeferredRoutine(dpc, dpc->DeferredContext, NULL, NULL);
      CHECK(K.Irql == DISPATCH_LEVEL && K.Spins == 0);
      K.Irql = old;
    }
  return any;
}
VOID KeFlushQueuedDpcs(VOID) {
  CHECK(K.Irql == 0);
  while (RunDpcs()) {
  }
  RtlZeroMemory(Unflushed, sizeof(Unflushed));
}

static struct {
  PKTIMER Timer;
  PKDPC Dpc;
  ULONGLONG Due;
} KTimers[16];
VOID KeInitializeTimer(PKTIMER Timer) { RtlZeroMemory(Timer, sizeof(*Timer)); }
BOOLEAN KeCancelTimer(PKTIMER Timer) {
  CHECK(K.Irql <= DISPATCH_LEVEL);
  for (ULONG i = 0; i < 16; i++)
    if (KTimers[i].Timer == Timer) {
      KTimers[i].Timer = NULL;
      return TRUE;
    }
  return FALSE;
}
BOOLEAN KeSetTimer(PKTIMER Timer, LARGE_INTEGER Due, PKDPC Dpc) {
  const BOOLEAN was = KeCancelTimer(Timer);

  CHECK(Due.QuadPart < 0);
  for (ULONG i = 0; i < 16; i++)
    if (KTimers[i].Timer == NULL) {
      KTimers[i].Timer = Timer;
      KTimers[i].Dpc = Dpc;
      KTimers[i].Due = K.Clock + (ULONGLONG)(-Due.QuadPart + 9) / US;
      return was;
    }
  CHECK(FALSE && "too many timers");
  return was;
}

typedef struct TIMER {
  PEXT_CALLBACK Callback;
  PVOID Context;
  BOOLEAN Used, Set;
  ULONGLONG Due;
} TIMER;
static TIMER Timer[16];
PEX_TIMER ExAllocateTimer(PEXT_CALLBACK Callback, PVOID Context,
                          ULONG Attributes) {
  CHECK(K.Irql <= DISPATCH_LEVEL);
  if (++K.Allocations == K.FailAt)
    return NULL;
  for (ULONG i = 0; i < 16; i++)
    if (!Timer[i].Used) {
      Timer[i].Callback = Callback;
      Timer[i].Context = Context;
      Timer[i].Used = TRUE;
      Timer[i].Set = FALSE;
      K.Timers++;
      return (PEX_TIMER)&Timer[i];
    }
  CHECK(FALSE && "too many timers");
  return NULL;
}
BOOLEAN ExSetTimer(PEX_TIMER Object, LONGLONG Due, LONGLONG Period,
                   PEXT_SET_PARAMETERS Parameters) {
  TIMER *t = (TIMER *)Object;
  const BOOLEAN was = t->Set;

  CHECK(K.Irql <= DISPATCH_LEVEL && t->Used && Due < 0 && Period == 0);
  t->Set = TRUE;
  t->Due = K.Clock + (ULONGLONG)(-Due + 9) / US;
  return was;
}
BOOLEAN ExDeleteTimer(PEX_TIMER Object, BOOLEAN Cancel, BOOLEAN Wait,
                      PEXT_DELETE_PARAMETERS Parameters) {
  TIMER *t = (TIMER *)Object;

  CHECK(K.Irql == 0 && t->Used && Cancel && Wait);
  t->Used = FALSE;
  K.Timers--;
  return t->Set;
}
static BOOLEAN RunTimers(VOID) {
  BOOLEAN any = FALSE;

  CHECK(K.Irql < DISPATCH_LEVEL);
  for (ULONG i = 0; i < 16; i++) {
    if (KTimers[i].Timer != NULL && KTimers[i].Due <= K.Clock) {
      KTimers[i].Timer = NULL;
      KeInsertQueueDpc(KTimers[i].Dpc, NULL, NULL);
      any = TRUE;
    }
    if (Timer[i].Used && Timer[i].Set && Timer[i].Due <= K.Clock) {
      const KIRQL old = K.Irql;

      Timer[i].Set = FALSE;
      K.Irql = DISPATCH_LEVEL;
      Timer[i].Callback((PEX_TIMER)&Timer[i], Timer[i].Context);
      CHECK(K.Irql == DISPATCH_LEVEL && K.Spins == 0);
      K.Irql = old;
      any = TRUE;
    }
  }
  return any;
}

/* ---- waiting -------------------------------------------------------------------- */

VOID KeInitializeEvent(PRKEVENT Event, EVENT_TYPE Type, BOOLEAN State) {
  Event->Header.Type = (UCHAR)Type;
  Event->Header.SignalState = State;
}
LONG KeSetEvent(PRKEVENT Event, KPRIORITY Increment, BOOLEAN Wait) {
  const LONG old = Event->Header.SignalState;

  CHECK(K.Irql <= DISPATCH_LEVEL && !Wait);
  Event->Header.SignalState = 1;
  return old;
}
VOID KeClearEvent(PRKEVENT Event) { Event->Header.SignalState = 0; }

typedef struct MUTEX {
  FAST_MUTEX *Object;
  ULONG Owner;
} MUTEX;
static MUTEX Mutexes[16];
static MUTEX *FindMutex(const VOID *object) {
  for (ULONG i = 0; i < 16; i++)
    if (Mutexes[i].Object == object)
      return &Mutexes[i];
  return NULL;
}

static BOOLEAN Signalled(PVOID object) {
  if ((THREAD *)object >= Thread && (THREAD *)object < Thread + THREADS)
    return ((THREAD *)object)->Ended;
  if (FindMutex(object) != NULL)
    return FALSE;
  for (ULONG i = 0; i < 16; i++)
    if (object == (PVOID)&Mutexes[i])
      return Mutexes[i].Object == NULL;
  return ((PRKEVENT)object)->Header.SignalState != 0;
}
static VOID Consume(PVOID object) {
  if ((THREAD *)object >= Thread && (THREAD *)object < Thread + THREADS)
    return;
  if (((PRKEVENT)object)->Header.Type == SynchronizationEvent)
    ((PRKEVENT)object)->Header.SignalState = 0;
}

/* Threads of the driver have a higher priority than the test's. */
static BOOLEAN RunThreads(VOID) {
  BOOLEAN any = FALSE;

  CHECK(Self == 0 && K.Irql == 0);
  for (ULONG i = 1; i < THREADS && K.Clock >= K.Asleep; i++) {
    THREAD *t = &Thread[i];

    if (!t->Used || t->Ended)
      continue;
    if (t->Waits != NULL && !Signalled(t->Waits) &&
        (t->Until == 0 || K.Clock < t->Until))
      continue;
    any = TRUE;
    GiveTurn(i);
    CHECK(K.Irql == 0 && K.Spins == 0);
  }
  return any;
}

/* One round of everything but the calling thread. */
static VOID World(ULONGLONG limit) {
  static ULONG rounds;
  static ULONGLONG at;
  ULONGLONG next;
  BOOLEAN busy;

  CHECK(Self == 0 && K.Irql == 0);
  if (at != K.Clock) {
    at = K.Clock;
    rounds = 0;
  }
  CHECK(++rounds < 20000 && "time stands still");
  busy = DevicesStep();
  busy = DevicesInterrupt() || busy;
  busy = RunTimers() || busy;
  busy = RunDpcs() || busy;
  busy = RunThreads() || busy;
  WindowsStep();
  if (busy)
    return;
  next = DevicesNext();
  if (WindowsNext() != 0 && (next == 0 || WindowsNext() < next))
    next = WindowsNext();
  for (ULONG i = 0; i < 16; i++) {
    if (KTimers[i].Timer != NULL && (next == 0 || KTimers[i].Due < next))
      next = KTimers[i].Due;
    if (Timer[i].Used && Timer[i].Set && (next == 0 || Timer[i].Due < next))
      next = Timer[i].Due;
  }
  for (ULONG i = 1; i < THREADS && K.Clock >= K.Asleep; i++)
    if (Thread[i].Used && !Thread[i].Ended && Thread[i].Until != 0 &&
        (next == 0 || Thread[i].Until < next))
      next = Thread[i].Until;
  if (next == 0 || next > limit)
    next = limit;
  SetClock(next > K.Clock ? next : K.Clock + (next < limit));
}

static VOID Play(ULONGLONG microseconds) {
  const ULONGLONG end = K.Clock + microseconds;

  while (K.Clock < end)
    World(end);
}

/* Anything of higher priority may run here. */
static VOID Preempt(VOID) {
  static BOOLEAN inside;

  if (K.Chance == 0 || inside || K.Irql >= DEVICE_LEVEL || Random(K.Chance) != 0)
    return;
  inside = TRUE;
  K.Preemptions++;
  SetClock(K.Clock + Random(3));
  (void)DevicesStep();
  (void)DevicesInterrupt();
  inside = FALSE;
  if (K.Irql < DISPATCH_LEVEL) {
    inside = TRUE;
    (void)RunTimers();
    (void)RunDpcs();
    inside = FALSE;
  }
  if (K.Irql == 0 && Self == 0)
    (void)RunThreads();
}

/* The calling thread waits a little. */
static VOID Others(VOID) {
  static KEVENT never;

  if (Self == 0) {
    World(K.Clock + 100000);
    return;
  }
  Thread[Self].Waits = &never;
  Thread[Self].Until = K.Clock + 10;
  GiveTurn(0);
  Thread[Self].Waits = NULL;
  Thread[Self].Until = 0;
}

NTSTATUS KeWaitForSingleObject(PVOID Object, KWAIT_REASON Reason,
                               KPROCESSOR_MODE Mode, BOOLEAN Alertable,
                               PLARGE_INTEGER Timeout) {
  const ULONGLONG until =
      Timeout == NULL ? 0
                      : K.Clock + (ULONGLONG)(-Timeout->QuadPart + 9) / US;
  const ULONGLONG begin = K.Clock;

  CHECK(K.Irql == 0 && !Alertable);
  if (Timeout != NULL)
    CHECK(Timeout->QuadPart <= 0);
  if (Self == 0) {
    while (!Signalled(Object)) {
      if (Timeout != NULL && K.Clock >= until)
        return STATUS_TIMEOUT;
      CHECK(K.Clock - begin < 60000000 && "waits for ever");
      World(Timeout != NULL ? until : K.Clock + 100000);
    }
  } else {
    while (!Signalled(Object)) {
      if (Timeout != NULL && K.Clock >= until)
        return STATUS_TIMEOUT;
      Thread[Self].Waits = Object;
      Thread[Self].Until = Timeout != NULL ? until : 0;
      GiveTurn(0);
    }
    Thread[Self].Waits = NULL;
    Thread[Self].Until = 0;
  }
  Consume(Object);
  return STATUS_SUCCESS;
}

VOID ExAcquireFastMutexUnsafe(PFAST_MUTEX Mutex) {
  MUTEX *m;

  CHECK(Thread[Self].Critical != 0 && K.Irql <= APC_LEVEL);
  Preempt();
  m = FindMutex(Mutex);
  if (m != NULL) {
    CHECK(m->Owner != Self);
    while (m->Object == Mutex) {
      if (Self == 0) {
        World(K.Clock + 100000);
      } else {
        Thread[Self].Waits = m;
        GiveTurn(0);
        Thread[Self].Waits = NULL;
      }
    }
  }
  for (ULONG i = 0; i < 16; i++)
    if (Mutexes[i].Object == NULL) {
      Mutexes[i].Object = Mutex;
      Mutexes[i].Owner = Self;
      return;
    }
  CHECK(FALSE && "too many mutexes");
}
VOID ExReleaseFastMutexUnsafe(PFAST_MUTEX Mutex) {
  MUTEX *m = FindMutex(Mutex);

  CHECK(m != NULL && m->Owner == Self);
  m->Object = NULL;
}

/* ---- spin locks, rundown ----------------------------------------------------------- */

VOID KeInitializeSpinLock(PKSPIN_LOCK Lock) { *Lock = 0; }
VOID KeAcquireSpinLockAtDpcLevel(PKSPIN_LOCK Lock) {
  CHECK(K.Irql >= DISPATCH_LEVEL && *Lock == 0);
  *Lock = 1;
  K.Spins++;
}
VOID KeReleaseSpinLockFromDpcLevel(PKSPIN_LOCK Lock) {
  CHECK(*Lock == 1 && K.Irql >= DISPATCH_LEVEL);
  *Lock = 0;
  K.Spins--;
}
KIRQL KeAcquireSpinLockRaiseToDpc(PKSPIN_LOCK Lock) {
  KIRQL old = K.Irql;

  CHECK(old <= DISPATCH_LEVEL);
  Preempt();
  K.Irql = DISPATCH_LEVEL;
  KeAcquireSpinLockAtDpcLevel(Lock);
  return old;
}
VOID KeReleaseSpinLock(PKSPIN_LOCK Lock, KIRQL Irql) {
  KeReleaseSpinLockFromDpcLevel(Lock);
  KfLowerIrql(Irql);
  Preempt();
}
PLIST_ENTRY ExInterlockedInsertTailList(PLIST_ENTRY Head, PLIST_ENTRY Entry,
                                        PKSPIN_LOCK Lock) {
  CHECK(K.Irql <= DISPATCH_LEVEL && *Lock == 0);
  InsertTailList(Head, Entry);
  return NULL;
}

/* Count: twice the holders; odd: no more of them. */
VOID ExInitializeRundownProtection(PEX_RUNDOWN_REF Ref) { Ref->Count = 0; }
VOID ExReInitializeRundownProtection(PEX_RUNDOWN_REF Ref) {
  CHECK(Ref->Count == 1);
  Ref->Count = 0;
}
VOID ExRundownCompleted(PEX_RUNDOWN_REF Ref) { Ref->Count = 1; }
BOOLEAN ExAcquireRundownProtection(PEX_RUNDOWN_REF Ref) {
  if ((Ref->Count & 1) != 0)
    return FALSE;
  Ref->Count += 2;
  if (K.Yields && Self != 0 && K.Irql == 0)
    for (ULONG i = Random(100); i != 0; i--)
      Others();
  return TRUE;
}
VOID ExReleaseRundownProtection(PEX_RUNDOWN_REF Ref) {
  CHECK(Ref->Count >= 2);
  Ref->Count -= 2;
}
VOID ExWaitForRundownProtectionRelease(PEX_RUNDOWN_REF Ref) {
  CHECK(K.Irql <= APC_LEVEL);
  Ref->Count |= 1;
  while (Ref->Count != 1)
    Others();
}

/* ---- time, memory ------------------------------------------------------------------- */

ULONG64 KeQueryInterruptTimePrecise(PULONG64 Counter) {
  *Counter = K.Clock;
  return K.Clock * US;
}
VOID KeQuerySystemTimePrecise(PLARGE_INTEGER Time) {
  /* 2023-11-14 22:13:20 UTC, which the coprocessor model expects. */
  Time->QuadPart = (1700000000000ll + 11644473600000ll) * 10000ll;
}
LARGE_INTEGER KeQueryPerformanceCounter(PLARGE_INTEGER Frequency) {
  LARGE_INTEGER now;

  now.QuadPart = (LONGLONG)K.Clock;
  if (Frequency != NULL)
    Frequency->QuadPart = 1000000;
  return now;
}
VOID KeStallExecutionProcessor(ULONG Microseconds) {
  CHECK(Microseconds <= 50);
  SetClock(K.Clock + Microseconds);
}

typedef struct BLOCK {
  SIZE_T Size;
  ULONG Tag, Mark;
} BLOCK;
PVOID ExAllocatePool2(POOL_FLAGS Flags, SIZE_T Size, ULONG Tag) {
  BLOCK *b;

  CHECK(K.Irql <= DISPATCH_LEVEL && Size != 0);
  if (++K.Allocations == K.FailAt)
    return NULL;
  b = calloc(1, sizeof(*b) + Size);
  b->Size = Size;
  b->Tag = Tag;
  b->Mark = 0x600d600d;
  K.Pool++;
  return b + 1;
}
#define INSIDE(p)                                                              \
  ((PUCHAR)(p) >= (PUCHAR)Memory && (PUCHAR)(p) < (PUCHAR)Memory + b->Size)
VOID ExFreePoolWithTag(PVOID Memory, ULONG Tag) {
  BLOCK *b = (BLOCK *)Memory - 1;

  CHECK(K.Irql <= DISPATCH_LEVEL && b->Mark == 0x600d600d && b->Tag == Tag);
  for (ULONG i = 0; i < 32; i++) {
    CHECK(!INSIDE(Unflushed[i]) && "frees a DPC that may still run");
    CHECK((i >= 16 || !INSIDE(KTimers[i].Timer)) && "frees a timer that is set");
  }
  PoolFreed(Memory, b->Size);
  b->Mark = 0;
  K.Pool--;
  free(b);
}

ULONG DbgPrintEx(ULONG Component, ULONG Level, PCSTR Format, ...) { return 0; }

static void Fail(const char *file, int line, const char *what) {
  printf("%s:%d: %s  [%s] clock %llu irql %u thread %u\n", file, line, what,
         Where, K.Clock, K.Irql, Self);
  (fflush)(NULL);
  abort();
}
static VOID Describe(const char *format, ...) {
  va_list a;

  va_start(a, format);
  vsnprintf(WhereText, sizeof(WhereText), format, a);
  va_end(a);
  Where = WhereText;
}

#endif
