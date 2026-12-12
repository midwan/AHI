/* paulaconv: checks what the real paula.audio writes to chip RAM.
 *
 * Opens the real ahi.device in a given Paula mode, replaces the mixer hook
 * with one that fills each mix buffer from a fixed pseudo-random byte
 * stream, and wraps PreTimer/PostTimer. PreTimer records the chip buffer
 * pointers and leftover count the driver's conversion starts from; PostTimer
 * copies the bytes the conversion wrote. The mix stream and every chip
 * stream go to a file for comparison against the reference conversion on
 * the host.
 *
 * It also times each software interrupt with the EClock: PreTimer to
 * PostTimer, less the time spent inside the mixer hook, is the driver's own
 * cost (player hook call, conversion, leftover copy).
 *
 * Usage: paulaconv MODEID FRAMES OUTFILE [MIXFREQ]
 */
#include <exec/exec.h>
#include <dos/dos.h>
#include <devices/ahi.h>
#include <devices/timer.h>
#include <libraries/ahi_sub.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/ahi.h>
#include <proto/timer.h>
#include <string.h>
#include <stdlib.h>

/* Private paula.audio structure offsets, from the assembler listing of
   Drivers/Paula/paula_audio.a (identical for the builds compared). */
#define P_DOUBLEBUFFEROFFSET 0x28
#define P_AUDPTRS            0x2C
#define P_LOOPLEFTOVERS      0xC8
#define P_PLAYSOFTINT_CODE   (0x7E + 0x12)

#define RND_SIZE 65536UL

struct Library *AHIBase;
struct Device *TimerBase;

static UBYTE *rnd;
static ULONG rnd_pos;

static struct AHIAudioCtrlDrv *drv;
static ULONG frame_size;
static ULONG target_frames;

static UBYTE *mixlog;
static ULONG mixlog_cap, mixlog_len;
static UBYTE *outlog[4];
static ULONG outlog_cap, outlog_len[4];
static UBYTE *start_ptr[4];
static ULONG leftovers_before, mixed_this;
static volatile ULONG done;
static struct Task *main_task;
static ULONG done_sig;

static ULONG pre_calls, mix_calls, post_calls;
static ULONG frames_out;
static ULONG ec_pre_lo, ticks_driver, ticks_mix;
static ULONG errors;
static ULONG pre_offset, offset_flips;
static BOOL disabled;

extern void mix_stub(void);
extern void pre_stub(void);
extern void post_stub(void);

static struct Hook mix_hook;

static ULONG eclock(void)
{
  struct EClockVal ev;
  ReadEClock(&ev);
  return ev.ev_lo;
}

ULONG pre_c(struct AHIAudioCtrlDrv *ac)
{
  UBYTE *p = (UBYTE *) ac->ahiac_DriverData;
  ULONG off;
  int k;

  /* The driver reads the double-buffer offset right after PreTimer
     returns; an audio interrupt in between flips it when the driver runs
     late. Interrupts stay off until the first mixer call of this pass, so
     the pointers recorded here are the ones the conversion uses. */
  Disable();
  disabled = TRUE;
  off = *(ULONG *) (p + P_DOUBLEBUFFEROFFSET);
  pre_offset = off;
  ec_pre_lo = eclock();
  for (k = 0; k < 4; k++)
    start_ptr[k] = *(UBYTE **) (p + P_AUDPTRS + off + 4 * k);
  leftovers_before = *(ULONG *) (p + P_LOOPLEFTOVERS);
  mixed_this = 0;
  pre_calls++;
  return 0;   /* never skip mixing: the test needs every buffer */
}

void mix_c(struct AHIAudioCtrlDrv *ac, UBYTE *buf)
{
  ULONG n = ac->ahiac_BuffSamples * frame_size;
  ULONG t0;

  if (disabled) {
    UBYTE *p = (UBYTE *) ac->ahiac_DriverData;
    if (*(ULONG *) (p + P_DOUBLEBUFFEROFFSET) != pre_offset)
      offset_flips++;
    disabled = FALSE;
    Enable();
  }
  t0 = eclock();

  if (rnd_pos + n > RND_SIZE)
    rnd_pos = (rnd_pos + 7919) & 0x7fff;
  memcpy(buf, rnd + rnd_pos, n);
  if (!done && mixlog_len + n <= mixlog_cap) {
    memcpy(mixlog + mixlog_len, buf, n);
    mixlog_len += n;
  }
  rnd_pos += n;
  mixed_this += ac->ahiac_BuffSamples;
  mix_calls++;
  ticks_mix += eclock() - t0;
}

void post_c(struct AHIAudioCtrlDrv *ac)
{
  UBYTE *p = (UBYTE *) ac->ahiac_DriverData;
  ULONG after = *(ULONG *) (p + P_LOOPLEFTOVERS);
  ULONG played = leftovers_before + mixed_this - after;
  ULONG t = eclock();
  int k, j;

  post_calls++;
  if (done)
    return;
  ticks_driver += t - ec_pre_lo;
  if (played & 3)
    errors++;
  if (frames_out + played > outlog_cap) {
    done = 1;
    Signal(main_task, done_sig);
    return;
  }
  for (k = 0; k < 4; k++) {
    if (start_ptr[k] == NULL)
      continue;
    for (j = 0; j < k; j++)
      if (start_ptr[j] == start_ptr[k])
        break;
    if (j < k)
      continue;
    memcpy(outlog[k] + frames_out, start_ptr[k], played);
    outlog_len[k] = frames_out + played;
  }
  frames_out += played;
  if (frames_out >= target_frames) {
    done = 1;
    Signal(main_task, done_sig);
  }
}

__asm__(
"	.text\n"
"	.globl	_mix_stub\n"
"_mix_stub:\n"
"	movem.l	d0-d1/a0-a1,-(sp)\n"
"	move.l	a1,-(sp)\n"
"	move.l	a2,-(sp)\n"
"	jsr	_mix_c\n"
"	addq.l	#8,sp\n"
"	movem.l	(sp)+,d0-d1/a0-a1\n"
"	rts\n"
"	.globl	_pre_stub\n"
"_pre_stub:\n"
"	movem.l	d1/a0-a1,-(sp)\n"
"	move.l	a2,-(sp)\n"
"	jsr	_pre_c\n"
"	addq.l	#4,sp\n"
"	movem.l	(sp)+,d1/a0-a1\n"
"	rts\n"
"	.globl	_post_stub\n"
"_post_stub:\n"
"	movem.l	d0-d1/a0-a1,-(sp)\n"
"	move.l	a2,-(sp)\n"
"	jsr	_post_c\n"
"	addq.l	#4,sp\n"
"	movem.l	(sp)+,d0-d1/a0-a1\n"
"	rts\n");

static void step(const char *what)
{
  Printf("step: %s\n", what);
  Flush(Output());
}

static void put_l(BPTR fh, ULONG v)
{
  Write(fh, &v, 4);
}

int main(int argc, char **argv)
{
  struct MsgPort *port = NULL;
  struct AHIRequest *io = NULL;
  struct timerequest *treq = NULL;
  struct AHIAudioCtrl *actrl = NULL;
  ULONG mode, frames, mixfreq = 22050;
  ULONG x = 0x12345678, i;
  LONG sig;
  int k, rc = 20;
  BPTR lock;
  struct Process *me = (struct Process *) FindTask(NULL);

  if (argc < 4) {
    Printf("usage: paulaconv MODEID FRAMES OUTFILE [MIXFREQ]\n");
    return 20;
  }
  mode = strtoul(argv[1], NULL, 0);
  frames = strtoul(argv[2], NULL, 0);
  if (argc > 4)
    mixfreq = strtoul(argv[4], NULL, 0);

  /* ahi.device reads ENV:; a bare boot has no ENV: assign. */
  me->pr_WindowPtr = (APTR) -1;
  lock = Lock("ENV:", SHARED_LOCK);
  if (lock)
    UnLock(lock);
  else if ((lock = Lock("RAM:", SHARED_LOCK)) != 0) {
    if (!AssignLock("ENV", lock))
      UnLock(lock);
  }

  step("env assigned");
  main_task = FindTask(NULL);
  sig = AllocSignal(-1);
  if (sig < 0)
    return 20;
  done_sig = 1UL << sig;

  rnd = AllocVec(RND_SIZE, MEMF_ANY);
  mixlog_cap = frames * 8 + 65536;
  mixlog = AllocVec(mixlog_cap, MEMF_ANY);
  outlog_cap = frames + 8192;
  for (k = 0; k < 4; k++)
    outlog[k] = AllocVec(outlog_cap, MEMF_ANY | MEMF_CLEAR);
  if (!rnd || !mixlog || !outlog[0] || !outlog[1] || !outlog[2] || !outlog[3]) {
    Printf("no memory\n");
    goto out;
  }
  for (i = 0; i < RND_SIZE; i++) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rnd[i] = (UBYTE) (x >> 11);
  }

  port = CreateMsgPort();
  treq = (struct timerequest *) CreateIORequest(port, sizeof(*treq));
  if (!treq || OpenDevice("timer.device", UNIT_ECLOCK, (struct IORequest *) treq, 0)) {
    Printf("timer.device failed\n");
    goto out;
  }
  TimerBase = treq->tr_node.io_Device;

  step("timer open");
  io = (struct AHIRequest *) CreateIORequest(port, sizeof(*io));
  if (!io)
    goto out;
  io->ahir_Version = 4;
  if (OpenDevice("ahi.device", AHI_NO_UNIT, (struct IORequest *) io, 0)) {
    Printf("ahi.device failed\n");
    DeleteIORequest((struct IORequest *) io);
    io = NULL;
    goto out;
  }
  AHIBase = (struct Library *) io->ahir_Std.io_Device;

  step("ahi.device open");
  actrl = AHI_AllocAudio(AHIA_AudioID, mode, AHIA_MixFreq, mixfreq,
                         AHIA_Channels, 1, AHIA_Sounds, 1, TAG_DONE);
  if (!actrl) {
    Printf("AHI_AllocAudio(0x%lx) failed\n", mode);
    goto out;
  }
  drv = (struct AHIAudioCtrlDrv *) actrl;
  switch (drv->ahiac_BuffType) {
    case AHIST_M16S: frame_size = 2; break;
    case AHIST_S16S: frame_size = 4; break;
    case AHIST_M32S: frame_size = 4; break;
    case AHIST_S32S: frame_size = 8; break;
    default:
      Printf("unexpected buffer type 0x%lx\n", drv->ahiac_BuffType);
      goto out;
  }
  /* The 68000 ahi.device 4.18 has no 32-bit mixer: in HiFi modes it hands
     paula.audio a 16-bit buffer while the driver converts 32-bit frames.
     Give the driver the 32-bit buffer its HiFi routines expect; it
     allocates the mix buffer from ahiac_BuffSize when playback starts. */
  if ((mode >= 0x2000D && mode <= 0x20012) || mode == 0x20020 || mode == 0x20021) {
    BOOL stereo = (drv->ahiac_BuffType == AHIST_S16S
                   || drv->ahiac_BuffType == AHIST_S32S);
    drv->ahiac_BuffType = stereo ? AHIST_S32S : AHIST_M32S;
    frame_size = stereo ? 8 : 4;
    drv->ahiac_BuffSize = drv->ahiac_MaxBuffSamples * frame_size;
  }
  target_frames = frames;
  mix_hook.h_Entry = (HOOKFUNC) mix_stub;
  drv->ahiac_MixerFunc = &mix_hook;
  drv->ahiac_PreTimer = (BOOL (*)(void)) pre_stub;
  drv->ahiac_PostTimer = (void (*)(void)) post_stub;

  step("audio allocated, hooks installed");
  SetSignal(0, done_sig);
  AHI_ControlAudio(actrl, AHIC_Play, TRUE, TAG_DONE);
  for (i = 0; i < 1500 && !done; i++) {
    if (Wait(done_sig | SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
      break;
  }
  AHI_ControlAudio(actrl, AHIC_Play, FALSE, TAG_DONE);
  step("stopped");

  Printf("mode 0x%lx bufftype 0x%lx mixfreq %ld buffsamples %ld softint 0x%lx\n",
         mode, drv->ahiac_BuffType, drv->ahiac_MixFreq, drv->ahiac_BuffSamples,
         *(ULONG *) ((UBYTE *) drv->ahiac_DriverData + P_PLAYSOFTINT_CODE));
  Printf("bufftype after run 0x%lx buffsize %ld maxbuffsamples %ld\n",
         drv->ahiac_BuffType, drv->ahiac_BuffSize, drv->ahiac_MaxBuffSamples);
  Printf("pre %ld mix %ld post %ld frames %ld mixbytes %ld errors %ld\n",
         pre_calls, mix_calls, post_calls, frames_out, mixlog_len, errors);
  Printf("driver_ticks %ld mix_ticks %ld conv_ticks %ld\n",
         ticks_driver, ticks_mix, ticks_driver - ticks_mix);

  Printf("offset flips inside PreTimer-to-mixer window %ld\n", offset_flips);
  if (!done || errors || mix_calls == 0 || offset_flips) {
    Printf("FAIL: run incomplete\n");
    goto out;
  }
  {
    BPTR fh = Open(argv[3], MODE_NEWFILE);
    if (!fh) {
      Printf("cannot write %s\n", argv[3]);
      goto out;
    }
    put_l(fh, 0x50434E56);   /* 'PCNV' */
    put_l(fh, mode);
    put_l(fh, drv->ahiac_BuffType);
    put_l(fh, frames_out);
    put_l(fh, mixlog_len);
    put_l(fh, ticks_driver - ticks_mix);
    for (k = 0; k < 4; k++)
      put_l(fh, outlog_len[k]);
    Write(fh, mixlog, mixlog_len);
    for (k = 0; k < 4; k++)
      Write(fh, outlog[k], outlog_len[k]);
    Close(fh);
  }
  rc = 0;

out:
  if (actrl)
    AHI_FreeAudio(actrl);
  if (io) {
    CloseDevice((struct IORequest *) io);
    DeleteIORequest((struct IORequest *) io);
  }
  if (TimerBase) {
    CloseDevice((struct IORequest *) treq);
  }
  if (treq)
    DeleteIORequest((struct IORequest *) treq);
  if (port)
    DeleteMsgPort(port);
  for (k = 0; k < 4; k++)
    if (outlog[k])
      FreeVec(outlog[k]);
  if (mixlog)
    FreeVec(mixlog);
  if (rnd)
    FreeVec(rnd);
  FreeSignal(sig);
  return rc;
}
