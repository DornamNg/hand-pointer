// The 2D cursor: where the hand IS in the image becomes where the pointer IS
// on the screen.
//
// This is mapping B from the P0-3 experiment, promoted from a side-by-side
// comparison to the product cursor. A (ray -> plane) stays where it belongs,
// in the VR ray (`PointerMapper` + `PointerDebugDraw`); this script is the
// trackpad-like cursor for a flat screen (the CV10 Projector case).
//
// What it adds over the experiment:
//   * sensitivity is a live control (slider + [ ] keys), persisted across
//     runs (P1-10) -- the fov is the one number that depends on arm length,
//     distance and posture, so it must not be a recompile
//   * click feedback: a ripple at the click point, click / hold counters and
//     an explicit "ignored while lost" counter so a press that lands while
//     tracking is gone is not silently counted as a click
//   * the latch from `freezeWhilePinched` is kept (pinching changes finger
//     geometry, so both mappings drift at the moment of a click)
//
// Everything is camera-local (x right, y up, z forward, metres) -- the frame
// PointerReceiver already converts to -- so this script never touches the
// scene graph and cannot be thrown off by a transform.

using System.Threading;
using System.Collections.Generic;
using UnityEngine;

[RequireComponent(typeof(PointerReceiver))]
public class HandCursor2D : MonoBehaviour
{
    [Header("Mapping: hand position in the image (B)")]
    [Tooltip("Use the fingertip instead of the wrist as the hand point.")]
    public bool useFingertip = true;
    [Tooltip("Map the filtered palm centre (wrist -> middle-finger root " +
             "midpoint) instead of the fingertip ray. The fingertip sits on " +
             "the thumb side, so a left hand held between the cameras put the " +
             "square slightly right of centre while a right hand sat on " +
             "centre; the palm centre is mirror-symmetric. Falls back to the " +
             "fingertip ray when the sender does not provide it.")]
    public bool usePalmCenter = true;
    public float handLengthM = 0.11f;
    [Tooltip("Keep the cursor on screen like a mouse pointer: the hand " +
             "leaving the image clamps at the edge instead of vanishing.")]
    public bool clampToScreen = true;

    [Header("Frame: left camera -> head")]
    [Tooltip("The 2D screen is in front of the user's head, not the left " +
             "camera: the left camera is yawed 22.6 deg to the left, so a hand " +
             "held between the two cameras sits at x/z = tan(22.6+~6) = 0.55 " +
             "in its frame -- past tan(fov/2)=0.47 at 50 deg, i.e. clamped at " +
             "the right edge until the hand is moved to the left camera. " +
             "Turning this on rotates the hand point into the head frame. " +
             "Leave it off only if receiver.convertToHeadFrame is already on " +
             "and you want no baseline shift.")]
    public bool convertToHeadFrame = true;
    [Tooltip("Half the stereo baseline, metres: shifts the origin from the " +
             "left camera to the midpoint between the two cameras. The CV10 " +
             "stereo baseline is 121.6 mm (calibration.bin baseline_m = " +
             "0.121599), so half is 60.8 mm -- NOT half the 64 mm inter-pupil " +
             "distance: the cameras sit at the outer corners of the frame, " +
             "outside the eyes. With 0.032 every hand read ~+0.19 (+9% of " +
             "screen width) right of centre at 33 cm, which is what made a " +
             "left hand held centred look slightly right.")]
    public float halfBaselineM = 0.0608f;

    [Header("Sensitivity (P1-10)")]
    [Tooltip("Horizontal FOV of the virtual screen, degrees. SMALLER = the " +
             "cursor moves MORE for the same hand movement " +
             "(normalised = tan(theta) / tan(fov/2)). Shown to the user as a " +
             "multiplier relative to defaultFovDeg.")]
    public float horizontalFovDeg = 50f;
    // 17.5 deg is ~3.0x relative to the 50 deg default (tan25 / tan8.75).
    public float fastestFovDeg = 17.5f;
    public float slowestFovDeg = 90f;
    public float defaultFovDeg = 50f;
    public string fovPrefsKey = "hand_pointer.horizontalFovDeg";
    public bool showSensitivityPanel = true;

    [Header("Pinch")]
    [Tooltip("Hold the cursor still while the pinch is held. Pinching " +
             "changes the finger geometry, so the fingertip moves at the " +
             "moment of a click. Latching the position at press and releasing " +
             "it on let-go is what makes a click land where the user aimed.")]
    public bool freezeWhilePinched = true;
    [Tooltip("Seconds to ease from the latched position back to the live hand " +
             "position after a pinch ends. Without it the cursor snaps to " +
             "wherever the hand drifted while it was latched.")]
    public float releaseBlendSeconds = 0.15f;
    [Tooltip("Seconds to ease from the last shown position back to the live " +
             "hand position after tracking is re-acquired (P0-5). Without it " +
             "the cursor snaps across the screen when the hand comes back.")]
    public float reacquireBlendSeconds = 0.2f;

    [Header("Drawing")]
    public float cursorSize = 14f;
    public float rippleSeconds = 0.35f;
    public Color cursorColor = new Color(0.35f, 0.65f, 1f, 1f);
    public Color pinchTint = new Color(1f, 0.9f, 0.2f, 1f);
    public Color lostTint = new Color(1f, 0.45f, 0.25f, 0.55f);
    public Color rippleColor = new Color(1f, 1f, 1f, 0.9f);

    PointerReceiver receiver;

    // Events fire on the receiver's worker thread, so they are counted with
    // interlocked increments and drained on the main thread in Update. Nothing
    // touches Time or the GUI from the worker.
    int pendingPresses;
    int pendingReleases;

    struct Ripple
    {
        public Vector2 pos;
        public float start;
    }
    readonly List<Ripple> ripples = new List<Ripple>();

    // Latest normalised cursor position, in [-1, 1] with +y up.
    Vector2 cursor;
    bool valid;
    // Last good position survives a dropout so the cursor can dim in place
    // instead of disappearing; the screen position is still meaningful.
    bool hasCursor;
    bool latched;
    Vector2 latch;

    // Release / re-acquire blend: ease between the last shown position and
    // the live one instead of teleporting.
    bool wasPinched;
    bool wasValid;
    Vector2 blendFrom;
    float blendStart = -1f;
    float blendDuration = 0.15f;
    float lostSince = -1f;

    int clicks;
    int ignoredWhileLost;
    float lastHoldMs = -1f;
    float pressStartTime = -1f;

    void Awake()
    {
        receiver = GetComponent<PointerReceiver>();
        horizontalFovDeg = Mathf.Clamp(
            PlayerPrefs.GetFloat(fovPrefsKey, defaultFovDeg),
            fastestFovDeg, slowestFovDeg);
        receiver.Pressed += OnPressed;
        receiver.Released += OnReleased;
    }

    void OnDestroy()
    {
        if (receiver != null)
        {
            receiver.Pressed -= OnPressed;
            receiver.Released -= OnReleased;
        }
    }

    void OnApplicationQuit()
    {
        PlayerPrefs.Save();
    }

    void OnPressed()
    {
        Interlocked.Increment(ref pendingPresses);
    }

    void OnReleased()
    {
        Interlocked.Increment(ref pendingReleases);
    }

    float SensitivityFactor()
    {
        return Mathf.Tan(defaultFovDeg * 0.5f * Mathf.Deg2Rad) /
               Mathf.Tan(horizontalFovDeg * 0.5f * Mathf.Deg2Rad);
    }

    float MinSensitivity()
    {
        return Mathf.Tan(defaultFovDeg * 0.5f * Mathf.Deg2Rad) /
               Mathf.Tan(slowestFovDeg * 0.5f * Mathf.Deg2Rad);
    }

    float MaxSensitivity()
    {
        return Mathf.Tan(defaultFovDeg * 0.5f * Mathf.Deg2Rad) /
               Mathf.Tan(fastestFovDeg * 0.5f * Mathf.Deg2Rad);
    }

    void SetFov(float value)
    {
        float clamped = Mathf.Clamp(value, fastestFovDeg, slowestFovDeg);
        if (Mathf.Approximately(clamped, horizontalFovDeg)) return;
        horizontalFovDeg = clamped;
        PlayerPrefs.SetFloat(fovPrefsKey, horizontalFovDeg);
    }

    void SetSensitivity(float factor)
    {
        factor = Mathf.Clamp(factor, MinSensitivity(), MaxSensitivity());
        float fov = 2f * Mathf.Atan(
            Mathf.Tan(defaultFovDeg * 0.5f * Mathf.Deg2Rad) / factor) *
            Mathf.Rad2Deg;
        SetFov(fov);
    }

    void Update()
    {
        float now = Time.unscaledTime;

        // Keyboard fallback for the slider: [ = slower, ] = faster, R = reset.
        if (Input.GetKeyDown(KeyCode.LeftBracket))
            SetSensitivity(SensitivityFactor() - 0.05f);
        if (Input.GetKeyDown(KeyCode.RightBracket))
            SetSensitivity(SensitivityFactor() + 0.05f);
        if (Input.GetKeyDown(KeyCode.R))
            SetFov(defaultFovDeg);

        // Drain click edges on the main thread. A press that lands while the
        // hand is not tracked is counted separately and produces no ripple:
        // there is no position it could honestly have been aimed at.
        int presses = Interlocked.Exchange(ref pendingPresses, 0);
        int releases = Interlocked.Exchange(ref pendingReleases, 0);
        for (int i = 0; i < presses; ++i)
        {
            pressStartTime = now;
            if (valid && hasCursor)
            {
                clicks++;
                ripples.Add(new Ripple { pos = cursor, start = now });
            }
            else
            {
                ignoredWhileLost++;
            }
        }
        if (releases > 0 && pressStartTime >= 0f)
        {
            lastHoldMs = (now - pressStartTime) * 1000f;
            pressStartTime = -1f;
        }
        if (ripples.Count > 0)
            ripples.RemoveAll(r => now - r.start > rippleSeconds);

        if (receiver == null ||
            !receiver.TryGetRay(out Vector3 origin, out Vector3 dir))
        {
            if (valid) lostSince = now;
            valid = false;
            latched = false;
            wasPinched = false;
            wasValid = false;
            return;
        }

        // Pinch release edge: ease from the latched position to the live one
        // instead of jumping. The latch is what makes a click land; the hand
        // still drifts while it is held, and without a blend the cursor
        // teleports to the drifted position on the first open frame.
        bool pinched = receiver.Pinched;
        if (wasPinched && !pinched && latched && releaseBlendSeconds > 0f)
        {
            blendFrom = latch;
            blendStart = now;
            blendDuration = releaseBlendSeconds;
        }
        wasPinched = pinched;

        // Held pinch: replay the captured position and skip the recompute, so
        // the drift caused by the fingers closing never reaches the cursor.
        if (freezeWhilePinched && pinched && latched)
        {
            cursor = latch;
            valid = true;
            hasCursor = true;
            wasValid = true;
            lostSince = -1f;
            return;
        }

        Vector3 p;
        if (usePalmCenter && receiver.HasHandCenter)
        {
            p = receiver.HandCenter;
        }
        else
        {
            p = origin;
            if (useFingertip) p = origin + dir * handLengthM;
        }
        p = ToHeadFrame(p);
        if (p.z <= 0.05f)
        {
            if (valid) lostSince = now;
            valid = false;
            latched = false;
            wasValid = false;
            return;
        }

        Vector2 n = Normalise(p);
        if (clampToScreen)
            n = new Vector2(Mathf.Clamp(n.x, -1f, 1f), Mathf.Clamp(n.y, -1f, 1f));

        // Re-acquisition: ease from the last shown position to the live one,
        // so the cursor glides back instead of jumping across the screen.
        if (!wasValid && hasCursor && reacquireBlendSeconds > 0f)
        {
            blendFrom = cursor;
            blendStart = now;
            blendDuration = reacquireBlendSeconds;
        }

        // Release / re-acquire blend: smoothstep so the start and the end have
        // zero slope -- a linear blend still reads as a small kick at both ends.
        if (blendStart >= 0f)
        {
            float t = (now - blendStart) / blendDuration;
            if (t >= 1f)
            {
                blendStart = -1f;
            }
            else
            {
                float e = t * t * (3f - 2f * t);
                n = Vector2.Lerp(blendFrom, n, e);
            }
        }
        cursor = n;
        valid = true;
        hasCursor = true;
        wasValid = true;
        lostSince = -1f;

        // Press edge: capture now, hold until the release edge. The first
        // pinched frame still computes (so the latch is the position the user
        // aimed at), every later pinched frame replays it.
        if (freezeWhilePinched && pinched)
        {
            latch = cursor;
            latched = true;
            blendStart = -1f;
        }
        else
        {
            latched = false;
        }
    }

    /// Left camera frame -> head frame. The screen is in front of the head,
    /// not in front of one eye: rotate by the left camera's yaw, then shift
    /// the origin from the left eye to the point between the eyes.
    Vector3 ToHeadFrame(Vector3 p)
    {
        if (!convertToHeadFrame) return p;
        if (!receiver.convertToHeadFrame)
        {
            float yaw = receiver.leftEyeYawDeg * Mathf.Deg2Rad;
            float c = Mathf.Cos(yaw), s = Mathf.Sin(yaw);
            float xh = c * p.x - s * p.z;
            float zh = s * p.x + c * p.z;
            p = new Vector3(xh, p.y, zh);
        }
        p.x -= halfBaselineM;
        return p;
    }

    Vector2 Normalise(Vector3 p)
    {
        float tanH = Mathf.Tan(horizontalFovDeg * 0.5f * Mathf.Deg2Rad);
        float aspect = (Screen.height > 0) ? (float)Screen.width / Screen.height
                                           : 16f / 9f;
        float tanV = tanH / aspect;
        return new Vector2((p.x / p.z) / tanH, (p.y / p.z) / tanV);
    }

    /// Projects a camera-local point (left-camera frame, Unity axes) into the
    /// same normalised [-1, 1] space this cursor uses. Not clamped, so the
    /// caller can decide what to do with points off screen.
    public bool ProjectNormalised(Vector3 cameraLocalPoint, out Vector2 normalised)
    {
        Vector3 p = ToHeadFrame(cameraLocalPoint);
        if (p.z <= 0.05f)
        {
            normalised = Vector2.zero;
            return false;
        }
        normalised = Normalise(p);
        return true;
    }

    static float MapX(float n) => (n * 0.5f + 0.5f) * Screen.width;
    static float MapY(float n) => (0.5f - n * 0.5f) * Screen.height;

    void DrawSquare(float x, float y, float size, Color color)
    {
        Color prev = GUI.color;
        GUI.color = color;
        GUI.DrawTexture(new Rect(x - size * 0.5f, y - size * 0.5f, size, size),
                        Texture2D.whiteTexture);
        GUI.color = prev;
    }

    void DrawRipple(Ripple r, float now)
    {
        float t = (now - r.start) / Mathf.Max(rippleSeconds, 0.01f);
        if (t < 0f || t > 1f) return;
        float x = MapX(r.pos.x), y = MapY(r.pos.y);
        float size = cursorSize * (1.2f + 2.6f * t);
        float edge = 2f;
        Color c = rippleColor;
        c.a *= (1f - t);
        Color prev = GUI.color;
        GUI.color = c;
        GUI.DrawTexture(new Rect(x - size * 0.5f, y - size * 0.5f, size, edge),
                        Texture2D.whiteTexture);
        GUI.DrawTexture(new Rect(x - size * 0.5f, y + size * 0.5f - edge,
                                 size, edge), Texture2D.whiteTexture);
        GUI.DrawTexture(new Rect(x - size * 0.5f, y - size * 0.5f, edge, size),
                        Texture2D.whiteTexture);
        GUI.DrawTexture(new Rect(x + size * 0.5f - edge, y - size * 0.5f,
                                 edge, size), Texture2D.whiteTexture);
        GUI.color = prev;
    }

    void OnGUI()
    {
        if (receiver == null) return;
        float now = Time.unscaledTime;

        // The virtual screen: where normalised [-1, 1] lands.
        Color prev = GUI.color;
        GUI.color = new Color(1f, 1f, 1f, 0.12f);
        GUI.DrawTexture(new Rect(0, 0, Screen.width, 2), Texture2D.whiteTexture);
        GUI.DrawTexture(new Rect(0, Screen.height - 2, Screen.width, 2),
                        Texture2D.whiteTexture);
        GUI.DrawTexture(new Rect(0, 0, 2, Screen.height), Texture2D.whiteTexture);
        GUI.DrawTexture(new Rect(Screen.width - 2, 0, 2, Screen.height),
                        Texture2D.whiteTexture);
        GUI.color = prev;

        foreach (var r in ripples) DrawRipple(r, now);

        if (hasCursor)
        {
            float x = MapX(cursor.x), y = MapY(cursor.y);
            bool pinched = receiver.Pinched;
            Color c = !valid ? lostTint : (pinched ? pinchTint : cursorColor);
            // Dark backing square so the cursor stays visible on any content.
            DrawSquare(x, y, cursorSize + 4f, new Color(0f, 0f, 0f, 0.55f * c.a));
            DrawSquare(x, y, cursorSize, c);
        }

        GUI.color = valid ? cursorColor : new Color(1f, 0.45f, 0.25f, 1f);
        GUI.Label(new Rect(12, 100, 760, 140),
            $"CURSOR 2D   tracked {receiver.Tracked}   pinched {receiver.Pinched}" +
            $"   freeze {(freezeWhilePinched ? "on" : "off")}   " +
            $"dropped {receiver.DroppedPackets}\n" +
            $"pos {cursor.x,6:F3} {cursor.y,6:F3}   " +
            $"{(valid ? "" : (lostSince >= 0f ? $"LOST {(Time.time - lostSince) * 1000f:F0} ms" : "LOST"))}\n" +
            $"clicks {clicks}   ignored(lost) {ignoredWhileLost}   " +
            $"last hold {(lastHoldMs >= 0f ? lastHoldMs.ToString("F0") + " ms" : "-")}\n" +
            $"gesture {PointerReceiver.GestureName(receiver.GestureStable)}" +
            $"   (raw {PointerReceiver.GestureName(receiver.GestureRaw)})");

        if (showSensitivityPanel)
        {
            float width = 320f;
            Rect panel = new Rect(Screen.width - width - 12f, 12f, width, 66f);
            prev = GUI.color;
            GUI.color = new Color(0f, 0f, 0f, 0.5f);
            GUI.DrawTexture(panel, Texture2D.whiteTexture);
            GUI.color = Color.white;
            GUI.Label(new Rect(panel.x + 10f, panel.y + 6f, width - 20f, 22f),
                $"灵敏度 ×{SensitivityFactor():F2}   (FOV {horizontalFovDeg:F0}°)" +
                $"   [ ] 调节  R 复位");
            float factor = GUI.HorizontalSlider(
                new Rect(panel.x + 10f, panel.y + 32f, width - 20f, 18f),
                SensitivityFactor(), MinSensitivity(), MaxSensitivity());
            if (!Mathf.Approximately(factor, SensitivityFactor()))
                SetSensitivity(factor);
            GUI.color = prev;
        }
    }
}
