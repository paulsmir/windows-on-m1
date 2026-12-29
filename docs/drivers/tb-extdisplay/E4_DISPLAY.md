# E4: the second screen in Windows (GPU driver)

Design, 2026-12-26; section 9 says what was built and where it differs. Base: `arch/next-3133` = 3c80239f. Nothing here has run on
hardware. [SRC] = read in source, [DOC] = Microsoft Learn page, [HW] =
experiment, [HYP] = assumption, to be settled by the test named.

**Result wanted:** extend, duplicate and "second screen only" with a monitor on
the USB-C port, also when it is plugged in or removed at any moment.

## 1. Decision

E4 is a layer **in front of** the present display code, not a change of it.

* `DriverEntry` gets one line after `AdmissionBugcheckDisplayRegister`:
  `AdmissionDisplayExtRegister(RegistryPath, &initialization)`.
* **Switch off (default) and no display table in the firmware:** the function
  returns at once. The callback table is byte for byte the same, so every call
  from and to Windows is the same. **With the new Mu this is no longer so**, because there is a table: the next
  but one point applies. "All off is as 3137" holds for the callback table only without the table.
* **Switch on:** it saves the callbacks it needs and puts its own in their
  place. Each one serves the monitor itself and passes on what belongs to the
  panel to the saved callback, in the form that callback knows today:
  source 0, target 0, one path.
* **Display table present, switch off:** only `StartDevice` is taken, to hide
  the pipe's resources (section 5). Without this, a new firmware with an old
  setting would stop the GPU driver. The start receipt says so in one line. A table that the driver refuses is
  treated the same way: the rows are hidden by their place, not by the table (point 5), so the panel starts.

Why not extend `display.c`: the checks for source 0 and target 0 are spread over
`display.c`, `scanout_windows.c`, `mpo_windows.c`, `mpo_contract.c` and
`allocation_windows.c`. Changing them all would touch the path of the only screen
that works.

Switch: `ExtDisplay` (DWORD 1) in the service's `Parameters` key, read once in
`DriverEntry`. The device key is emptied at start (EXP3291).

## 2. What Windows asks for, and the answer with the switch on

| Request | Panel code today [SRC] | With the switch on |
|---|---|---|
| Start | 1 source, 1 child | panel starts first, unchanged. Then sources = 1 + pipes, children = 1 + connectors, from the table. If the pipe cannot start, the counts stay and the monitor is "not connected" |
| Child relations | child 0, internal | child 0 from the panel code, then one `DISPLAYPORT_EXTERNAL`, `HpdAwarenessInterruptible`, per connector; last entry stays zero [DOC]. Child number = target number |
| Child status, hot plug | always connected | true only when mode list and EDID (or its failure) have arrived. Changes go out with `DxgkCbIndicateChildStatus` (DISPATCH or lower [DOC]) |
| Device descriptor | "not supported" | EDID bytes at offset and length asked; past the end `STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA`, no EDID `STATUS_MONITOR_NO_DESCRIPTOR` [DOC] |
| Is this VidPN supported | one path 0 to 0 | empty: yes. Otherwise each path on its own rules, each target at most once, any source to any target. One source to two targets = duplicate |
| Recommend, enumerate | panel modes | per path; the pivot set is not touched [DOC]. Monitor: timings of the DCP's list only; source sizes that the pipe can scale to that timing |
| Commit | parses the VidPN itself | section 3 |
| Visibility, power flags | panel hidden or shown | per source: goes to every target of that source. `PathPoweredOff`: store the mode, do not light the monitor [DOC] |
| Flip (`SetVidPnSourceAddress`, `...MultiPlaneOverlay3`) | source 0 only | section 4 |
| Overlay caps and check | two planes for source 0 | source that drives only the panel: panel answer. Any other source: one plane. Windows checks all sources in one call: panel planes go to the panel code, the others are checked here |
| Vertical sync on/off | whole adapter | both. The per-source variant (`ControlInterrupt3`) stays unregistered and its capability 0 [DOC] |
| Shared primary | panel sizes, source 0 | also the sizes of the committed or offered monitor modes |
| Active path update, link info, gamma, scan line | answer for target 0 | target 1: identity only, no optional link features, no gamma, scan line "not supported" as on the panel today |
| Pointer | refused, Windows draws it | the same (E6 adds a plane) |
| Child power, adapter power, stop, remove, unload | | monitor: dark and `DcpCorePowerOff`, its flips go on (point 26). Adapter: pipe stops before the panel code, starts after it |
| GPU reset (TDR) | | passed on; the pipe keeps the last frame |

No capability bit changes in E4. Rotation, more modes, 10 bit, virtual modes: E5.
Pointer plane, second plane, lid, sleep: E6.

**Duplicate.** The pages read neither demand it from a driver nor say that Windows
replaces a refused one, so the driver does it: both pipes scan the same primary,
each scales on its own. Offered are only sizes that both can show.

**Connection model.** The driver uses child status for the panel, so also here.
The newer connector-change calls come with `SetTimingsFromVidPn`, which replaces
`CommitVidPn` [DOC] and would change the panel's path.

## 3. Commit

At PASSIVE level, without a lock held while waiting:

1. Read all affected paths into a plain route table: source, targets, size,
   stride, format, timing, scaling. `D3DDDI_ID_ALL` = all sources in one step.
2. Check everything before touching anything. With `MCC_ENFORCE` and no monitor:
   `STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY`, nothing changed.
3. Monitor first: `DcpCorePowerOn`, `DcpCoreSetMode`, wait for `JobDone`, **at most
   2 s** (one constant). 0.4 to 0.5 s was measured in m1n1 [HW]; the core itself
   would wait 8.5 s. Windows probably holds its display lock here [HYP], so the
   desktop may stand still. A commit that does not change the monitor never waits.
4. Then the panel: the same scan-out calls as today (`AdmissionScanoutCommit`,
   `SetVisible`) with the same values. If the VidPN has the one path 0 to 0, it goes
   unchanged to the present `CommitVidPn`.
5. The new route table becomes valid in one step for the flip path.

Failure or 2 s over: the old route table stays, the panel was not touched, the call
returns `STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED`. The worker ends the abort
outside the call: the old mode again, or pipe reset and "monitor gone, monitor
new". If the panel's step fails, the worker sets the monitor's old mode. The
receipt records how long each commit took.

Source and target need not have the same number: "second screen only" may arrive as
source 0 to target 1.

## 4. Flips and vertical sync

* The flip call may come at device interrupt level; the core is not allowed
  there. So the call only checks and stores: one slot per pipe, latest wins,
  exchanged without a lock. A DPC runs the core (`DcpCorePresent`).
* The pipe maps the whole local segment (segment 2, one contiguous range) once
  at pipe start and removes it only after a confirmed stop. So no flip needs a
  map call, and no late frame can hit a hole. The mapping is **read-only**: Linux
  `io-pgtable-dart.c` has a no-write bit for this DART type (first format, bit 7)
  [SRC; not tried on this DART]. It is one more field in the chip row; a type
  without it is an accepted limit, named in the row. The panel's mapping stays as
  it is. A primary must lie inside the segment and match the committed size.
* `FrameDone` reports the new address (or the plane's `PresentId`) with
  `DxgkCbNotifyInterrupt` inside `DxgkCbSynchronizeExecution`, target = the
  monitor. A dropped frame is reported with the one that replaced it.
* The DCP reports only shown frames. Between them a timer locked to the last
  `FrameDone` gives the sync at the mode's rate.
* Duplicate: a source's flip is reported as done only when **both** pipes show it;
  until then both targets report the old address. So Windows never reuses a
  picture that one screen still reads. For this the panel code receives a copy of
  the Windows interface with our `NotifyInterrupt`. Without a duplicate route that
  function is one flag read and the call to Windows: no lock, no allocation.
* The panel does not wait for a slow partner for ever. After 4 periods of the slower
  target (one constant) the monitor leaves the pair. The held address is reported
  as soon as one of these is **confirmed**: the monitor shows a newer one, or its
  DART entries are gone and the TLB is invalidated. "The coprocessor is stopped"
  is not counted: the pipe's scan-out reads memory without the coprocessor.
  Until then the picture is held. The worker starts the pipe reset at once and
  reports the monitor as gone.
  If none can be confirmed, the panel goes on after
  the reset deadline and the receipt says so. Rules for this case:
  * Only with a mapping that carries the no-write bit. On a type without the bit
    duplicate is not offered.
  * The pipe stays off for the rest of the boot unless a later stop is confirmed.
    No silent retry. Its translation tables are never freed or reused.
  * **Accepted limit:** the pipe can only read, so memory stays intact, but the
    stale picture on the lost monitor may show memory that Windows has since given
    to another program.
* Monitor gone while flips run: each is completed by the timer until Windows takes the
  path away. A flip never waits for a cable.

## 5. Pipe, port, resources

One pipe object per table row: DCP core and hardware back end of E2, one worker
thread (all PASSIVE work), one DPC, one timer. The worker owns every request; a
spin lock at DISPATCH serializes the core.

| Port event | Pipe |
|---|---|
| `Available(epoch, lanes)` | `Acquire`, then `DcpCoreConnect` |
| `Hpd` low or high, pulse | to the core; low = monitor gone |
| core asks `Link` | worker calls the port's `Link`, then `DcpCoreLinkDone` |
| `Going(deadline)` | report "not connected", `DcpCoreDisconnect`, `Release` within 200 ms, also when the DCP does not answer |

The callback only stores the event and wakes the worker (E3 rule: no call from
inside the callback). No port driver, no table, wrong table: panel only.

**Resources.** Mu adds the pipe's registers and lines 469 and 481 to `APPL0002` in
E7. Today's parsers refuse unknown memory and a second level line [SRC]. Our
`StartDevice` therefore passes on a copy of `DxgkCbGetDeviceInformation` that
removes the rows of the pipe: everything behind the panel's own part (section 9, point 5).
If such a row does not match the table exactly, or there is no table that explains it, it is hidden all the
same, the pipe stays off and the panel starts. A foreign row **among** the panel's own ones is left for the present
parsers, as today. The parsers stay as they are.
All lines arrive as message 0 (EXP2272): our interrupt routine asks its own two status
registers first, then always calls the panel's routine.

## 6. Files

| File in `render-admission` | Content |
|---|---|
| `src/display_ext_route.c`, `include/display_ext_route.h` | plain C: routes, legality, size and scaling rules, duplicate completion, sync clock |
| `src/display_ext_vidpn_windows.c` | the VidPN and child callbacks |
| `src/display_ext_pipe.c`, `include/display_ext_pipe.h` | plain C: life of a pipe from port to picture and back |
| `src/display_ext_pipe_windows.c` | pipe object: memory, registers, interrupt, worker, commit wait |
| `src/display_ext_flip_windows.c` | flips, vertical sync, duplicate, reports to Windows |
| `src/display_ext_port_windows.c` | finds the ports of the USB-C driver, gives each to a free pipe |
| `src/display_ext_windows.c` | registration, interface copy, resource filter |
| `include/render_admission.h` | one own block: one pointer in the context, one prototype |
| `src/driver.c`, the project file | one line; the new files and those of `apple-dcp` |

Paging, pool, scheduler, `BeginJob`, receipts, `display.c`, `scanout_windows.c`: not
touched.

## 7. Proof offline

1. **Off = the same.** `DriverEntry` on a model of Windows, base and new, switch
   absent or 0: same callback table, same start result (1 source, 1 child), same recorded calls
   to Windows and to the scan-out page. Also with the display table present.
2. **On, no monitor:** the panel's scan-out page sees the same accesses as at the base for
   start, mode set, 1000 flips, hide, stop.
3. A model of Windows' VidPN objects drives the real callbacks: every topology,
   every pivot, every listed mode, refusals; each acquired object is released.
4. The E2 firmware model and the E3 port model behind it: cable removed after
   every single step, also inside a commit; late answers; two pipes in one table.
5. Duplicate with unequal rates: no address is reported while one pipe reads it.
   A monitor pipe that stops answering: at every point of a flip, with the proof
   working or failing. The panel goes on within the bound.
6. Every safeguard is removed once; a test must fail. Then an independent review
   and the build with `/W4 /WX /analyze`.

## 8. Open, and what settles it

| # | Question | Settled by |
|---|---|---|
| D1 | Do three or four lines on one adapter connect? Two are proven (EXP2272) | first hardware run; counters per source |
| D2 | Is 2 s in `CommitVidPn` enough, and does the panel's desktop stand still meanwhile? | the time in the receipt |
| D3 | Room for primaries: 3440x1440 needs 19 MiB each, segment 2 has 384 MiB, peak seen 248 (EXP3267) | receipt; if refused, a smaller mode, never a crash |
| D4 | Does a second source change the panel's speed? | GravityMark with the switch on, no monitor, against a control of the same evening; keep rule: not below control minus 0.2 % |
| D6 | Is the no-write bit accepted by this DART? | E7: read the entries back and check the bit. A refused write is provoked only if a way without a hang is known |
| D7 | Does Windows always flip again to a source whose screens a commit has changed? The driver counts on it (point 11) | E7: a move between panel and monitor on a desktop that stands still |
| D8 | Does a flip without planes ever come when no picture is being destroyed? Then black would be wrong (point 22) | first hardware run: count these flips and note what came just before |
| D9 | Backstop at `Unload` for an adapter that Windows never removed (EXP3181) | **Decided and built** on 2026-12-29 (architect). `DexUnload` runs before the panel's code: it marks the adapter as gone, ends timers, DPCs and threads and waits for them. From the mark on no register, no ACPI method, no port call and no function of Windows' display code is used, and what a coprocessor may still read stays allocated. The value `Wom1DisplayExtUnload` = number of pipes that needed it; it is absent if the removal had done its work. Never seen on hardware |
| D5 | Order of commit, visible and first flip on a new path: not in the pages read | every order in the model; hold the last picture or black |

## 9. As built

**Shape**

1. The panel's code sees a **view** of the VidPN: only its own path, as source 0 to
   target 0. The view belongs to the calling thread. Functions that `display.c`
   does not use are empty; a test compares the lists.
2. The driver's context structure is unchanged. The pipe rows are taken out of a
   copy of the resource list. `GetDeviceInformation` and `NotifyInterrupt` are the
   only two functions replaced for the panel's code.
3. The pipe's life is plain C with a clock from outside, so the same code runs in the
   model. The Windows part gives it memory, registers, events and a thread.
4. The worker, the DPC and the interrupt share the core through one word (owner,
   "look again"). Nobody waits for it: who finds it taken leaves a mark, and the
   owner looks once more.

**Firmware contract (E7)**

5. A table `APDP` names each pipe's registers and its number of lines. In
   `APPL0002` the pipe rows come after the GPU's. A pipe's lines come directly after the
   memory row of its coprocessor: lines are matched by **position**, because Windows
   gives the driver its own vectors and not the numbers of the firmware.
   The panel's part ends at the first memory row behind an interrupt. All behind it is hidden from the
   panel's code, whatever the table says or if it was refused. The order is safe to rely on: Microsoft says
   of the raw and the translated list "Both versions represent the same set of hardware resources, in the
   same order", and the raw one is the firmware's. Matching by the raw numbers was considered and left out: it
   would need the same promise to join the two lists. If the order were ever different, the panel's
   driver would refuse its rows; start 1 shows that with everything switched off.
6. The coprocessor's reset pulse is the ACPI method `DRST(pipe)`, answer 1.
7. The lines must be low when Windows starts. A coprocessor that is still talking
   from the firmware would raise one before the driver can silence it, and with the switch off nobody would
   ever serve it. m1n1 checks it before the guest starts: processor stopped, mailbox empty, no error in the two DARTs,
   both lines low. Only then the pipe enters the owner mark and Windows sees its rows.

**Duplicate and flips**

8. A held picture is free when the pipe's mapping is gone and the TLB says so.
   This is done before anything else when a pipe is late, so it needs no answer
   from the coprocessor.
9. A pipe that could not be stopped or hidden is dead for this load of the driver.
   After a new load it is used only after a reset that was confirmed.
   This is the **one exception** of the rule that a picture is released only when
   the pipe provably no longer reads it. If hiding cannot be confirmed even after
   the reset, Windows gets the picture back all the same (`DexReleaseExpired`), or
   the whole desktop would stand still. It is allowed only because the mapping has
   the no-write bit: the pipe could show foreign memory, but never change it.
10. Windows is told at every vertical sync what is on screen. If that address has been
    flipped to again since, no address is named: Windows would take the old report
    for the new flip and write into the picture on screen. The test found this one
    (flips without number, three screens).
11. Flips to a source that only the panel shows go straight to the panel's code and
    are not recorded. A monitor that takes such a source over starts black and
    waits for the next flip. It must not get the last picture that was recorded
    there: that memory may belong to another program by now. The test found this
    one too.
    **First run: it stays black until the next flip.** An idea only, not built:
    remember the newest flip also of sources that only the panel shows, and use it
    while path, size and visibility have not been interrupted since; otherwise
    report the monitor gone and back once if no flip comes within 1 s.
12. The interrupt line is level: a message that nobody reads would call the routine for
    ever. So the routine halts the coprocessor and empties the mailbox whenever the
    core does not listen, also right after a reset. Only during the reset pulse does it
    leave the registers alone. A line that goes up while `DRST` still runs would hold
    that processor for ever, so the method must do no more after the pulse than
    return. E7 checks how many messages the first pulse leaves.

**Commit**

13. A commit that fails or takes too long is undone by a new commit of the old mode; there
    is no separate abort. The panel is not touched before all pipes are done.
    **A path that goes off never stops the panel.** Its pipe has the same 2 s; after
    that the commit goes on without it. The pipe leaves its group, starts again as soon
    as its worker runs, and what it showed stays counted as in use until then. So the
    panel's flips keep going through the group until the next commit, and Windows is
    told that a picture is finished only when the pipe has let go of it, too. Limit:
    if Windows destroys the old buffers instead of flipping them, there is no way to
    hold it back; a pipe that is stuck may then show foreign memory until its worker
    runs, but cannot change it.
14. If the panel changes from one source to another, it is dark meanwhile. Else it
    would show the old source's picture after Windows has given that memory away.
    For the same reason "visible" is not passed on while the panel has no path.
    When it gets a path again, it is told what Windows last said about the source:
    Windows need not repeat it.

**Ports**

15. An `Available` event carries the port's number, because the DCP must know which
    PHY it drives. Zero is a valid number.
16. Pipes stop before ports. A port that is removed while in use is treated like a
    pulled cable. If the removal is called off, the port is opened again [DOC].
17. A port's notification is never ended while the port lock is held, except inside
    that notification or after the adapter's own has ended.
    Microsoft (IoUnregisterPlugPlayNotificationEx): a driver may end a notification from
    inside its own callback. The one exception is a registration with "include existing
    interfaces" that has not returned yet. The port's notification has no such flag, and
    its callback waits for the port lock, which the registering thread holds. Only the
    adapter's own notification has the flag, and that one is never ended from inside. [DOC]

18. A pipe that is done with its port, or dead, gives it back and looks once more,
    so that a waiting port gets the pipe.

**Behaviour of the panel's code that stays as it is**

19. It offers all its sizes also beside a pinned source size and refuses the wrong
    ones later. It does not regard the pivot target when it computes scaling. Both
    are allowed; the model accepts them.
20. If no screen at all has a path and Windows still makes source 0 visible, the panel
    shows its last picture. The call is passed on unchanged, as without monitors.

**After the second review**

21. An old mode that is no longer possible, though nobody waits for an answer: the
    monitor is reported gone and comes back, so that Windows chooses again. Otherwise
    it would be "connected" and black.
22. A flip without planes makes the monitor black. The recorded crash EXP955 shows when
    Windows sends it: `DxgkDestroyAllocation` switches the planes off because the
    picture's memory goes away. The panel keeps its last picture there, because its
    broker cannot take a plane off. To be seen in the first hardware run: does this
    flip ever come in another situation (D8)? The flip is reported as the panel's code does it, layer 0
    with identifier 0, but only when no screen of the source shows the picture any more. The receipt counts them.
23. A second start without a removal frees the old pipes before the panel's code
    starts, and only when no processor is in the interrupt routine any more.
24. When the adapter leaves D0, and at a shutdown, all pipes stop: hidden, coprocessor
    reset, port given back. We do not rely on a restart resetting this block. It takes
    2 s at most, writes nothing to the registry (closed by then, EXP2405), and a second
    call does nothing. The panel's code gets its call unchanged, afterwards. At D0 the
    pipes start again, with the same ports. A worker that is stuck for longer than 2 s
    is left behind: then the pipe may still be reading when the machine goes down.
25. One processor at a time reads a pipe's messages. The two lines need not share one
    interrupt lock; the second processor leaves, and the level line calls again.

**After the reviews of 2026-12-29**

26. A monitor sleeps by its own power state (`DxgkDdiSetPowerState` of the child), at once and without a failure,
    also if it was pulled. The pipe goes dark and its power goes off, the mode is kept, and flips go on: "DxgkDdiPresent
    operations must still be honored by the driver while monitors are turned off". It wakes by the same four signs as
    the panel: its D0; its source made visible; a commit with its path and no flag; a commit with
    `PathPowerTransition` followed by a picture. `PathPoweredOff` never lights it. After waking it waits for a new
    picture: the last one's memory may be another program's.
27. When the panel loses its path and a monitor has one, the panel's code is told "not visible". Without that
    it believed its source was still seen, and the next power-on showed the last picture it had.
28. A commit with the same paths is carried out again if the pipe has meanwhile given up the mode by itself (sleep of
    the adapter, a mode that failed). Before, the monitor stayed black.
29. A path that is switched off needs no timing: it may be gone with the monitor.
30. A picture is judged by the allocation, and only one that can be scanned out is taken.
31. A flip may list a second plane that it switches off. Windows gets both identifiers back. If only the second plane is
    listed, the picture stays. An enabled second plane is refused; the check never offered it.
    [HYP] Microsoft's page does not say what a listed, disabled plane means. The panel's code reports each listed plane,
    and this one does the same.
32. `DxgkDdiPresent` for a flip without the GPU: "the driver's DxgkDdiPresent function must validate the source
    surface". The panel's code accepts only its own size, so a picture of a monitor's size is judged here. All
    others go to the panel's code unchanged.
33. The first act of a pipe is a reset, also without a port. So a pipe that cannot be stopped is known, and off,
    before a monitor depends on it.
34. At removal the pipes end first, then the panel's code, and only then the memory is freed that its last
    vertical sync may still read.
35. Old receipts are deleted at the start of the driver, so that none is taken for new. Only without a table they
    stay: after a start that hung, the standing firmware is started, and there they are read.
36. The end of a unit waits for its thread without a limit, at stop and at unload. That is on purpose: a thread that
    runs on would use a stopped device or freed code, which is worse than waiting. Every wait inside the thread has its
    own limit. Two calls end when somebody else does: the ACPI method and the port driver's functions. Where Windows
    must not be held, at power-off, the limit is 2 s (point 24).

**Model**

`tests/display_ext_on_test.c` compiles the real driver files with the real Windows
headers and runs them on a model of the kernel, of Windows' display part, of the DCP
firmware and of the ports, on one deterministic clock. This is a model, not
recorded behaviour: no recording of the external DCP exists yet (E2_STATE.md).

Each of 179 safeguards of the Windows part, those of the second review included, was
removed once, and the tests had to fail. 168 did (three of them by a run that did not
end within 900 s of processor time; the normal run needs about 50 s). The other eleven:

- Three only save work: the panel's code is called directly when no monitor has a
  path; the sizes of its source are not listed twice; an idle pipe's registers are not
  read at every interrupt of the GPU.
- Eight need two processors at the same instant, which the model does not have: a
  report that comes while another processor reports; the wait for a running interrupt
  routine, once in general and once before the reset pulse; the second halt before
  that pulse, for mail that an earlier pulse left; a late pipe leaves its group before
  its worker runs; an older flip that finishes after a newer one; no DPC
  from the interrupt routine after a pipe has ended; a port that is offered to a pipe
  while that one dies. These need a reader.
- For the same reason two more are not in the list: the memory barrier before the wait
  for the interrupt routine, and that wait before the last DPCs are flushed. Both were
  found by reading, not by a test.

The wait before the old pipes are freed is tested with a real second processor (a
thread). The removals were made on the code of `aca1e4987`, which also compiles and links
with MSVC for ARM64 without a compiler or linker warning. One of them was noticed only
after a test was added for it: the sync reports are off after a new start.

Besides the written stories, 1000 random stories of each of two kinds passed; the last
state was run with 300 of each.

## 10. Receipts

Values of the service key. All are deleted at the start of the driver when the firmware has a table.

| Value | Meaning |
|---|---|
| `Wom1DisplayExtHidden` | rows kept from the panel's code |
| `Wom1DisplayExtTable` | why the table was refused; absent if it was not |
| `Wom1DisplayExtStart`, `...Pipes` | status, 0xC0000018 = an area that the table gives to the pipe is memory that Windows uses; number of pipes made, **also those that could not be stopped** |
| `Wom1DisplayExtPort`, `...PortKept` | status of the last port that was opened |
| `Wom1DisplayExtCommitMs`, `...CommitStatus` | the last commit |
| `Wom1DisplayExtDead`, `...Expired`, `...Unload` | sections 4 and 9; absent if all is well |
| `Wom1DisplayExtPipe<target>` | the state of one pipe, below; written by its thread when a word changes |

`Wom1DisplayExtPipe1` holds 18 little-endian 32-bit words:

| # | Word | |
|---|---|---|
| 0 | Version | 1 |
| 1 | Pipe | number in the firmware's table |
| 2, 3 | Stage, Highest | now, and the highest since the start: 0 nothing, 1 port offered, 2 processor started, 3 it answers, 4 port held, 5 link, 6 mode list and EDID, 7 Windows knows the monitor, 8 mode set, 9 pictures |
| 4 | ResetStep | 1 the pulse was not confirmed, 2 the processor still runs, 3 tables or mailbox not in order, **4 all confirmed** |
| 5 | ResetAnswer | what `DRST` returned, 1 = seen; or the error of the call |
| 6 | Dead | given up for this load |
| 7, 8 | Failures, LastFailure | of the processor (`DCP_FAILURE`) |
| 9 to 13 | Restarts, Losses, Aborted, Floods, Pulses | |
| 14, 15 | Modes, EdidBytes | modes and 0 bytes: the EDID was not read |
| 16 | ReadOnly | the mapping has the no-write bit (D6) |
| 17 | NoPlanes | flips without a plane (D8) |

## PORTABILITY

Number of pipes, connectors, sources, streams, registers and limits come from the
table and the rows of `drivers/apple-dcp`. The monitor code knows no chip name.
Target 0 = internal panel is a table entry: a machine without a panel starts at
the first connector. More than one pipe is covered by the model test only.
