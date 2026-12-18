// Drop-in receiver for the hand-pointer UDP channel, option A.
//
// The pipeline reports the hand in the LEFT CAMERA frame (x right, y down,
// z forward, metres) and says nothing about heads or eyes. This is the other
// half of that deal: parse, convert to Unity's axes, expose a ray.
//
// Two things this file deliberately does NOT do:
//
//  * It does not build the ray as "eye through fingertip". That construction
//    looks right and is not: at half a metre the fingertip is so close to the
//    eye that its direction is dominated by WHERE the hand is, not where it
//    POINTS. Measured on real data the two directions differ by 70 degrees.
//    Pointing is the hand's aim vector, full stop.
//
//  * It does not matter whether the ray starts at the wrist or the fingertip:
//    those differ only along the ray, so they are the same line. Pick whichever
//    makes your depth reporting read better.
//
// See docs/pointer-frame-contract.md.

using System;
using System.Globalization;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Threading;
using UnityEngine;

public class PointerReceiver : MonoBehaviour
{
    [Header("Transport")]
    public int port = 47811;
    public bool listenOnStart = true;

    [Header("Frame")]
    [Tooltip("Rotate out of the left camera frame into a head frame. The left " +
             "camera is yawed this many degrees to the user's LEFT. Leave this " +
             "off when this object IS the left camera; turn it on only when " +
             "the hierarchy has a head but no left eye. Getting it backwards " +
             "shifts everything by 22.6 degrees, which looks like a bug in the " +
             "pipeline rather than in the scene.")]
    public float leftEyeYawDeg = 22.6f;
    public bool convertToHeadFrame = false;

    [Tooltip("Report the ray origin at the fingertip instead of the wrist. " +
             "Same ray line, different parameter origin.")]
    public bool originAtFingertip = false;
    public float handLengthM = 0.11f;

    public bool Tracked { get; private set; }
    public bool Pinched { get; private set; }
    public Vector3 AimOrigin { get; private set; }
    public Vector3 AimDirection { get; private set; } = Vector3.forward;
    public long TimestampNs { get; private set; }
    public int DroppedPackets { get; private set; }

    /// 21 hand landmarks in the same camera-local Unity frame as the ray
    /// (x right, y up, z forward, metres), indexed by MediaPipe's numbering.
    /// Use CopyLandmarks: the array is written on the receive thread.
    public const int LandmarkCount = 21;
    public bool HasLandmarks { get; private set; }
    /// Rule-classifier gesture codes appended after the landmarks (field 75 =
    /// raw frame, field 76 = stabilised): index into HandGesture, i.e.
    /// 0 None, 1 Closed_Fist, 2 Open_Palm, 3 Pointing_Up, 4 Thumb_Down,
    /// 5 Thumb_Up, 6 Victory, 7 ILoveYou. -1 when the sender omitted them or
    /// tracking is lost.
    public int GestureRaw { get; private set; } = -1;
    public int GestureStable { get; private set; } = -1;
    /// Filtered palm centre in the same camera-local Unity frame as the ray
    /// (x right, y up, z forward, metres), appended after the gesture codes
    /// (fields 77-79). It is the midpoint of wrist and middle-finger root --
    /// the hand's mirror-symmetric point -- so the 2D cursor lands on centre
    /// for a left hand exactly as for a right one. False when the sender
    /// omitted the fields or the middle-finger root was not measured; the
    /// cursor then falls back to the index fingertip ray.
    public bool HasHandCenter { get; private set; }
    public Vector3 HandCenter { get; private set; }

    public static string GestureName(int code)
    {
        switch (code)
        {
            case 0: return "None";
            case 1: return "Closed_Fist";
            case 2: return "Open_Palm";
            case 3: return "Pointing_Up";
            case 4: return "Thumb_Down";
            case 5: return "Thumb_Up";
            case 6: return "Victory";
            case 7: return "ILoveYou";
            default: return "-";
        }
    }

    readonly Vector3[] landmarks = new Vector3[LandmarkCount];

    /// Copies the latest 21 landmarks into `destination` (length >= 21) and
    /// returns whether they came from a tracked packet. Points that were not
    /// measured arrive as Vector3.zero.
    public bool CopyLandmarks(Vector3[] destination)
    {
        lock (gate)
        {
            if (!HasLandmarks || destination == null ||
                destination.Length < LandmarkCount)
                return false;
            Array.Copy(landmarks, destination, LandmarkCount);
            return true;
        }
    }

    public event Action Pressed;
    public event Action Released;

    readonly object gate = new object();
    UdpClient socket;
    Thread worker;
    volatile bool running;
    int lastSequence = -1;

    void Start()
    {
        if (listenOnStart) Begin();
    }

    public void Begin()
    {
        if (running) return;
        socket = new UdpClient(port);
        running = true;
        worker = new Thread(ReceiveLoop) { IsBackground = true };
        worker.Start();
    }

    void OnDestroy()
    {
        running = false;
        if (socket != null) { socket.Close(); socket = null; }
        if (worker != null) { worker.Join(200); worker = null; }
    }

    void ReceiveLoop()
    {
        var from = new IPEndPoint(IPAddress.Any, 0);
        while (running)
        {
            byte[] payload;
            try { payload = socket.Receive(ref from); }
            catch (SocketException) { break; }
            catch (ObjectDisposedException) { break; }
            Parse(Encoding.ASCII.GetString(payload));
        }
    }

    void Parse(string line)
    {
        var f = line.Split(' ');
        if (f.Length < 4 || f[0] != "HVPP1") return;

        if (!int.TryParse(f[1], out int sequence)) return;
        if (!long.TryParse(f[2], out long timestampNs)) return;
        if (!int.TryParse(f[3], out int flags)) return;

        bool pressed = (flags & 2) != 0;
        bool released = (flags & 4) != 0;

        lock (gate)
        {
            if (lastSequence >= 0 && sequence != lastSequence + 1)
                DroppedPackets += Math.Max(0, sequence - lastSequence - 1);
            lastSequence = sequence;
            TimestampNs = timestampNs;
            Pinched = (flags & 8) != 0;

            // Fewer than 11 fields means tracking was lost. The aim is NOT
            // repeated by the sender: a stale vector that looks valid is worse
            // than no vector, and coasting is the consumer's call.
            if (f.Length >= 11 &&
                TryVec(f, 4, out Vector3 aim) && TryVec(f, 7, out Vector3 origin))
            {
                if (convertToHeadFrame)
                {
                    aim = LeftEyeToHead(aim);
                    origin = LeftEyeToHead(origin);
                }
                Vector3 dir = aim.normalized;
                if (originAtFingertip) origin += dir * handLengthM;
                Tracked = true;
                AimDirection = dir;
                AimOrigin = origin;

                // Landmarks are appended after the 12 base fields
                // (HVPP1 seq t flags ax ay az ox oy oz gap palm): 21 x 3
                // floats starting at index 12. A sender without them (older
                // probe) simply leaves this off; HasLandmarks stays false.
                const int landmarkStart = 12;
                if (f.Length >= landmarkStart + LandmarkCount * 3)
                {
                    bool ok = true;
                    for (int i = 0; i < LandmarkCount; ++i)
                    {
                        if (!TryVec(f, landmarkStart + i * 3, out Vector3 p))
                        {
                            ok = false;
                            break;
                        }
                        landmarks[i] = convertToHeadFrame
                            ? LeftEyeToHead(p) : p;
                    }
                    HasLandmarks = ok;
                }
                else
                {
                    HasLandmarks = false;
                }

                // Gesture codes follow the landmarks. Optional: an older probe
                // leaves them out and the codes stay at -1.
                const int gestureStart = landmarkStart + LandmarkCount * 3;
                if (f.Length > gestureStart + 1 &&
                    int.TryParse(f[gestureStart], out int rawCode) &&
                    int.TryParse(f[gestureStart + 1], out int stableCode))
                {
                    GestureRaw = rawCode;
                    GestureStable = stableCode;
                }
                else
                {
                    GestureRaw = -1;
                    GestureStable = -1;
                }

                // Palm centre follows the gesture codes (fields 77-79).
                // Optional: older probes omit it and the cursor falls back to
                // the fingertip ray. Unmeasured is sent as 0 0 0.
                const int centerStart = gestureStart + 2;
                if (f.Length >= centerStart + 3 &&
                    TryVec(f, centerStart, out Vector3 center) &&
                    center.sqrMagnitude > 0f)
                {
                    HandCenter = convertToHeadFrame
                        ? LeftEyeToHead(center) : center;
                    HasHandCenter = true;
                }
                else
                {
                    HandCenter = Vector3.zero;
                    HasHandCenter = false;
                }
            }
            else
            {
                Tracked = false;
                HasLandmarks = false;
                GestureRaw = -1;
                GestureStable = -1;
                HandCenter = Vector3.zero;
                HasHandCenter = false;
            }
        }

        // Events fire on the worker thread; marshal if your handler touches
        // the scene graph.
        if (pressed) Pressed?.Invoke();
        if (released) Released?.Invoke();
    }

    static bool TryVec(string[] f, int start, out Vector3 value)
    {
        value = Vector3.zero;
        if (f.Length < start + 3) return false;
        if (!float.TryParse(f[start + 0], NumberStyles.Float,
                            CultureInfo.InvariantCulture, out float x)) return false;
        if (!float.TryParse(f[start + 1], NumberStyles.Float,
                            CultureInfo.InvariantCulture, out float y)) return false;
        if (!float.TryParse(f[start + 2], NumberStyles.Float,
                            CultureInfo.InvariantCulture, out float z)) return false;
        // Vendor frame is x right / y DOWN / z forward; Unity is y up.
        value = new Vector3(x, -y, z);
        return true;
    }

    // The left camera looks 22.6 deg to the user's left, so in camera
    // coordinates the head's forward axis is (sin, 0, cos); rotating by
    // -22.6 deg about the vertical undoes it.
    //
    // The yaw lives entirely in the xz plane, so the vendor-to-Unity y flip
    // (already applied by TryVec) is untouched and y passes through as-is --
    // doing the flip here as well was the first version's bug, and it inverted
    // the pitch of every sample.
    Vector3 LeftEyeToHead(Vector3 v)
    {
        float theta = leftEyeYawDeg * Mathf.Deg2Rad;
        float c = Mathf.Cos(theta), s = Mathf.Sin(theta);
        float xh = c * v.x - s * v.z;
        float zh = s * v.x + c * v.z;
        return new Vector3(xh, v.y, zh);
    }

    /// A ray in the local frame selected above. Use this when you want the
    /// numbers, not a world-space ray.
    public bool TryGetRay(out Vector3 origin, out Vector3 direction)
    {
        lock (gate)
        {
            origin = AimOrigin;
            direction = AimDirection;
            return Tracked;
        }
    }

    /// The same ray, placed in the scene by this object's own transform.
    ///
    /// This is the one to use for Physics.Raycast. Everything above is in a
    /// camera-local frame; feeding it to a world-space API unchanged puts the
    /// ray at the scene origin pointing along the camera's own axes, which
    /// looks like "the tracking is wrong" instead of "the transform was
    /// skipped". The first version of PointerDebugDraw made exactly that
    /// mistake.
    public bool TryGetWorldRay(out Vector3 origin, out Vector3 direction)
    {
        if (!TryGetRay(out Vector3 localOrigin, out Vector3 localDirection))
        {
            origin = Vector3.zero;
            direction = Vector3.forward;
            return false;
        }
        origin = transform.TransformPoint(localOrigin);
        direction = transform.TransformDirection(localDirection).normalized;
        return true;
    }
}
