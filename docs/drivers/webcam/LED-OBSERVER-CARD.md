# Camera indicator observer: operator card

Status: decision adopted (architect, 2026-11-18). This card is offline; nothing has been built or run.

Until the positive control (part 2) has passed with Pavel present, camera runs stay attended. Run 0.7.1.1 (9d1db4a5) keeps its LED window on his list.

**Pavel's total time:**
- about 5 min once (part 1);
- about 25 min for the control (part 2), most of it the boot into macOS and back.

The observer is the existing bench phone (bench-cam: Honor 9 on USB to the bench Mac, app `local.benchcam`, no network and no microphone). No new device and no new mechanism.

---

## 1. Что Павел делает один раз (≈ 5 мин)

**Механизм — уже работающий.** Телефон подключён USB‑кабелем к Mac стенда. Снимок делается по adb, файл забирается тоже по adb и остаётся только в `.local/bench-cam/` на этом Mac. Сеть не участвует.

**Разрешения.** Всё нужное уже дано при установке bench-cam 2026-11-15: отладка по USB «Всегда разрешать с этого компьютера», установка приложения по USB и три переключателя «Запуск приложений» для Bench Cam. **Новых разрешений и системных настроек на Mac или на телефоне не требуется.**

Единственное новое разрешение — в macOS на J313, только для контроля (часть 2): при первом запуске Photo Booth macOS спросит доступ к камере. Это даёт Павел. Снимков в Photo Booth не делать; хватает окна предпросмотра.

**Шаги:**
1. Телефон стоит как сейчас: горизонтально, кабель подключён, экран телефона можно выключить. В кадре — верхняя рамка ноутбука с объективом камеры, на кадре 2026-11-15 он виден.
2. Крышку ноутбука держать под одним и тем же углом и не двигать ноутбук. Сдвиг определяется автоматически и делает наблюдение недействительным (часть 3).
3. Сказать сессии «телефон стоит». Сессия:
   - делает снимок в полном разрешении (`--width 3968`);
   - размечает область `lid-led` вокруг объектива (около 0.33 0.21 0.43 0.28 кадра) командой `bench-cam region set`;
   - показывает Павлу кадр с разметкой.
4. Если объектив не в кадре или в блике — Павел чуть поворачивает телефон, и шаг 3 повторяется.

## 2. Положительный контроль, при Павле (≈ 25 мин)

Цель — доказать, что наблюдатель различает **горящий** и **тёмный** индикатор при свете в комнате на этот момент. Под Windows зажечь индикатор пока нечем (наш драйвер ещё не стримит), поэтому горящее состояние делается в macOS.

1. **Windows, тёмное состояние.** Обычный рабочий стол, камеру никто не использует. Сессия: `snap.sh --width 3968 --region lid-led --every 4 --count 10 --label "LEDCTL-<n> win-dark"`. ≈ 1 мин.
2. Павел загружает J313 в macOS (≈ 5 мин).
3. **macOS, тёмное состояние.** Ни одно приложение камеры не открыто. Та же команда с меткой `mac-dark`, 10 кадров.
4. **macOS, горящее состояние.** Павел открывает Photo Booth; индикатор горит, Павел подтверждает это глазами и называет время по `date`. Сессия снимает 10 кадров с меткой `mac-lit`.
5. Photo Booth закрыть, ещё 10 кадров `mac-dark-2`. Открыть снова, ещё 10 кадров `mac-lit-2`. Два цикла нужны, чтобы покрыть разброс автоэкспозиции.
6. **Если без Павла будут прогоны при другом свете** (например, ночью без света), шаги 3–5 повторяются с этим светом. Каждый набор света — свой контроль, ≈ +5 мин.
7. Павел возвращает J313 в m1n1 и Windows (≈ 5 мин). Ещё 10 кадров `win-dark-2`.

**Критерий прохождения** (считает читатель, часть 4):
- каждый `lit`‑кадр классифицирован как горящий, каждый `dark`‑кадр — как тёмный, 100 %, не менее 20 кадров каждого состояния;
- зазор: минимум оценки горящих не меньше 2× максимума тёмных и не меньше 6σ шума рамки;
- все кадры зарегистрированы: объектив найден в пределах 3 px от эталона.

Не прошёл — наблюдатель не допущен, прогоны остаются с Павлом.

**Запись:**
- Кадры остаются только в `.local/bench-cam/` (не отслеживается git), sha256 каждого — в локальном `.local/bench-cam/led-control-<n>.json`.
- В ledger (EXPERIMENTS.md, CHANGES.csv) попадают только идентификатор контроля, UTC‑время начала и конца, счётчики (`lit 20/20, dark 40/40`), оценки (минимум горящих, максимум тёмных, σ, порог) и диапазоны экспозиции и освещённости.
- Ни одно изображение и ни один путь к кадру не попадает в отслеживаемые файлы.

## 3. Rule for unattended runs

A run uses the control that matches its light. If no passed control matches, the whole run is "observer invalid".

**Per frame.** A frame is **valid** only if all of these hold:
- the phone status and capture are OK, and the sidecar says `settled: true`;
- registration: the lens is found within 3 px of the control position, and the normalised correlation of the `lid-led` crop with the control reference is ≥ 0.9;
- exposure: ISO × exposure time lies within the control's range ±1 EV;
- ambient: the mean of the wall reference region lies within the control's range ±25 %.

Score S is the green excess G − max(R, B) in a 5×5 window at the calibrated LED position, searched ±3 px, in units of the bezel noise σ.

| Frame verdict | Condition |
|---|---|
| **lit** | valid and S ≥ T, where T is midway between the control's lit minimum and dark maximum |
| **dark** | valid and S ≤ 1.5 × the control's dark maximum |
| **indeterminate** | valid but between the two; treated as invalid |
| **invalid** | any validity check fails: phone moved or asleep, capture failed, exposure or light outside the control's range, or the lens not found |

**Per run window**, from 10 s before the driver starts to 10 s after its shutdown:
- **observed lit (at t):** any valid lit frame. A lit frame is never discarded, even when other frames in the window are invalid: it is evidence for the LED rule (a privacy finding if no `CH_START` was sent).
- **observed dark:** every frame in the window is valid and dark, and no gap between frames exceeds 6 s. This means dark at the sampled instants only: a pulse shorter than the interval (≈ 5 s) is not excluded, and the receipt says so.
- **observer invalid:** anything else. **Observer invalid = not observed.** The run is not counted for the LED rule, and the ledger records "not observed (observer invalid: <reason>)".

**Re-control** is needed when:
- registration fails on two consecutive runs;
- the phone or the laptop was moved;
- the light condition has no passed control;
- 30 days have passed since the last control.

## 4. What the bench needs

**Capture.** Already exists. Start it before the package is installed or the device is started, and stop it after the shutdown window:
```
tools/bench-cam/snap.sh --width 3968 --region lid-led --every 4 --count <N> --label "EXPnnnn led" --json
```
N = ceil((window_s + 20) / 5); one frame is about 4–5 s in the 2026-11-15 soak. The run's UTC driver timestamps (receipt / ETW) are what the reader aligns against.

**Reader: `tools/camera-led/led_read.py`** (beside bench-cam, which is kept untracked). Python 3 + Pillow (present on the Mac); read-only on frames.
- `calibrate --control LEDCTL-<n> --lit <frames> --dark <frames>`:
  - finds the LED position (the peak of green excess in lit frames), the lens reference patch, σ, T, and the exposure and ambient ranges;
  - applies the pass criterion of part 2;
  - writes `.local/bench-cam/led-control-<n>.json` (untracked) and prints only counts and scores.
- `classify --control LEDCTL-<n> --window <start>Z <end>Z <frames>`:
  - prints per-frame verdicts and the run verdict of part 3 as JSON: counts, first/last UTC, S max, T and reasons;
  - this JSON's numbers are what go into the ledger.

**Test: `tests/test_led_read.py`** (18 tests). Synthetic frames are generated inside the test: a dark bezel, a lens dot, a green LED dot and noise. No real image is tracked. Cases:
1. calibration pass;
2. a calibration with overlapping lit and dark scores is rejected;
3. a lit frame and a dark frame are classified correctly;
4. a frame shifted by 10 px is invalid;
5. exposure +2 EV is invalid;
6. ambient +50 % is invalid;
7. one lit frame among valid dark frames gives "observed lit at t";
8. a 7 s gap makes the run "observer invalid";
9. an invalid frame among dark frames makes the run "observer invalid", with the reason recorded;
10. an indeterminate score counts as invalid.

**Owner.** The reader and test belong next to bench-cam. I can write both in this worktree on request (offline, about 1 h). They must pass before the control session, so that the control is evaluated by the same code that later judges unattended runs.

## 5. Session card under macOS (2026-11-18, about 16:15-17:15 local)

Reader `tools/camera-led/led_read.py` at the commit named in the hand-over.

**Change since abbaf291.**
- A control frame whose capture did not settle, or that lacks its sidecar, is excluded and counted (`lit_unsettled` / `dark_unsettled`).
- The minimum of 20 applies to the remaining frames, and every counted frame must still register and classify correctly.
- Reason: on the bench phone 11 of 77 full-resolution stills were unsettled.
- For unattended runs an unsettled frame stays **invalid**.

**The bench has, before Pavel starts:**
1. `status.sh` OK, plus one fresh calibration frame `--width 3968`.
2. Regions set and checked on that frame:
   - `lid-led` around the lens: about `0.33 0.21 0.43 0.28` on the 2026-11-15 framing; re-check it.
   - `led-ambient` on the wall, not on a screen: about `0.05 0.01 0.24 0.09`.
3. One fixed option set for every frame of the session: `--width 3968 --focus <focus_diopters of the calibration frame> --region lid-led`.
4. The EXPERIMENTS BEFORE entry (control id `LEDCTL-1`).
5. At the end of the Windows block, in Windows: 10 frames labelled `LEDCTL-1 win-dark-1`.

**How the bench knows a phase began.** Only from Pavel's message: "открыл, ЧЧ:ММ:СС" or "закрыл, ЧЧ:ММ:СС". The bench starts the phase capture 5 s after that message (12 frames, about 1 min), labels it, and announces the end. Frames taken before a confirmation are not used.

**Павел (≈ 22 мин):**

| # | Шаг | Время |
|---|---|---|
| 1 | Загрузить J313 в macOS, войти. Свет в комнате — как для будущих прогонов, во время сессии не менять. Угол крышки и яркость экрана не трогать. | ≈ 5 мин |
| 2 | Ничего не открывать. Стенд снимает `mac-dark-1`. | ≈ 1 мин |
| 3 | Открыть Photo Booth. Если macOS спросит доступ к камере — **разрешить**; это единственное разрешение. Убедиться, что зелёная точка горит, написать «открыл, ЧЧ:ММ:СС». Не заслонять крышку от телефона. Стенд снимает `mac-lit-1`. | ≈ 1,5 мин |
| 4 | Закрыть Photo Booth (⌘Q), убедиться, что точка погасла, написать «закрыл, ЧЧ:ММ:СС». Стенд снимает `mac-dark-2`. | ≈ 1,5 мин |
| 5 | Повторить шаги 3–4 ещё два раза (циклы 2 и 3; всего 3 горящие и 4 тёмные фазы). | ≈ 6 мин |
| 6 | Отозвать разрешение: Системные настройки → Конфиденциальность и безопасность → Камера → Photo Booth выключить. Если macOS доступ не спрашивала, отзывать нечего — так и сказать. | ≈ 1 мин |
| 7 | Вернуть J313 в Windows обычным путём стенда. Стенд снимает `win-dark-2` (10 кадров). | ≈ 5 мин |
| 8 | Только если ночью будут прогоны при другом свете: до шага 6 поменять свет и повторить шаги 2–4 (свой контроль `LEDCTL-2`). | + 5 мин |

**The bench then runs:**
```
led_read.py calibrate --control LEDCTL-1 --lit <mac-lit frames> --dark <mac-dark + win-dark frames>
```
- Passed means at least 20 lit and at least 20 dark counted frames, all classified correctly, with the separation and registration of part 2.
- The ledger gets only the printed counts, scores, ranges and UTC.

**If it passes, what changes and what stays attended.**
- Camera runs whose LED rule is "must stay dark" can run without Pavel (stage 1 and the detection runs), under the light of a passed control. Each run needs:
  - the series covering −10 s … +10 s around the driver window;
  - `led_read.py classify` with its verdict recorded.
- "Observer invalid" means the run is not counted and is repeated.
- Any "observed lit" without `CH_START` is a privacy finding and stops the line.
- Still attended:
  - the first stage-2 run (first `CH_START`, LED on iff frames). The control's lit state came from macOS, so Pavel confirms once that the observer and his eyes agree under Windows;
  - any new control: phone or laptop moved, new light, or 30 days passed;
  - any run after a privacy finding;
  - every step that needs a physical action.
