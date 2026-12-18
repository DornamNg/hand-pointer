// Two cursor mappings, drawn side by side, so the choice between them is made
// by looking at the screen instead of by arguing about it.
//
//   A (orange) -- ray hits a plane. The aim direction (wrist -> index tip) is
//                intersected with a plane `planeDistance` metres in front of
//                the camera; the hit point is the cursor. This is what a
//                laser pointer does, and it is what the current ray already
//                describes.
//
//   B (blue)  -- the hand's own position in the image. The fingertip (or
//                wrist) 3D point is projected to normalised image coordinates
//                (x/z, y/z) and that becomes the cursor. This is what a
//                trackpad does: the cursor goes where the hand IS, not where
//                it points.
//
// The two are NOT the same thing even though both come from the same ray:
// A depends only on the direction, B depends only on the position. Move the
// hand sideways without turning the finger and only B moves; rotate the finger
// in place and only A moves. That difference is the whole point of the test.
//
// Everything is camera-local (x right, y up, z forward, metres) -- the frame
// PointerReceiver already converts to -- so this script never touches the
// scene graph and cannot be thrown off by a transform.

using UnityEngine;

[RequireComponent(typeof(PointerReceiver))]
public class CursorExperiment : MonoBehaviour
{
    [Header("Shared screen")]
    [Tooltip("Horizontal half-FOV of the virtual screen, degrees. Maps " +
             "normalised coordinates to pixels; the value only sets how much " +
             "hand movement fills the screen, not the mapping's shape. " +
             "SMALLER = cursor moves MORE for the same hand movement " +
             "(normalised = tan(theta) / tan(fov/2)).")]
    public float horizontalFovDeg = 50f;

    [Header("A: ray -> plane")]
    [Tooltip("Distance in front of the camera where the aim ray is cut. " +
             "Larger values make A less sensitive to angle jitter and more " +
             "sensitive to aim error.")]
    public float planeDistance = 1.2f;

    [Header("B: hand position in the image")]
    [Tooltip("Use the fingertip instead of the wrist as the hand point.")]
    public bool useFingertip = true;
    public float handLengthM = 0.11f;

    [Header("Drawing")]
    public float cursorSize = 14f;
    // Orange, not green: PointerDebugDraw already draws the 3D aim ray in
    // green, and a green cursor square is indistinguishable from it -- the
    // user reported "the green ray keeps moving while pinched", which is the
    // ray (it is not frozen), not cursor A.
    public Color colorA = new Color(1f, 0.55f, 0.1f, 1f);
    public Color colorB = new Color(0.35f, 0.65f, 1f, 1f);
    public Color pinchTint = new Color(1f, 0.9f, 0.2f, 1f);

    [Header("Pinch")]
    [Tooltip("Hold the cursor still while the pinch is held. Pinching " +
             "changes the finger geometry, so BOTH mappings drift at the " +
             "moment of a click -- the aim vector bends as the index finger " +
             "curls and the fingertip itself moves. Latching the position at " +
             "press and releasing it on let-go is what makes a click land " +
             "where the user aimed.")]
    public bool freezeWhilePinched = true;

    PointerReceiver receiver;

    // Latest normalised cursor positions, each in [-1, 1] with +y up.
    Vector2 cursorA;
    Vector2 cursorB;
    bool validA;
    bool validB;

    // Position captured at the press edge, held until the release edge.
    bool latched;
    Vector2 latchA;
    Vector2 latchB;

    void Awake()
    {
        receiver = GetComponent<PointerReceiver>();
    }

    void Update()
    {
        if (receiver == null || !receiver.TryGetRay(out Vector3 origin,
                                                    out Vector3 dir))
        {
            validA = validB = false;
            latched = false;
            return;
        }

        // Held pinch: replay the captured position and skip the recompute, so
        // the drift caused by the fingers closing never reaches the cursor.
        if (freezeWhilePinched && receiver.Pinched && latched)
        {
            cursorA = latchA;
            cursorB = latchB;
            validA = validB = true;
            return;
        }

        validA = validB = false;

        float tanH = Mathf.Tan(horizontalFovDeg * 0.5f * Mathf.Deg2Rad);
        float aspect = (Screen.height > 0) ? (float)Screen.width / Screen.height
                                           : 16f / 9f;
        float tanV = tanH / aspect;

        // ---- A: intersect the aim ray with the plane z = planeDistance ----
        if (dir.z > 0.05f)
        {
            float t = (planeDistance - origin.z) / dir.z;
            if (t > 0f)
            {
                Vector3 hit = origin + dir * t;
                cursorA = new Vector2(hit.x / (planeDistance * tanH),
                                      hit.y / (planeDistance * tanV));
                validA = true;
            }
        }

        // ---- B: normalised image position of the hand point ----
        Vector3 p = origin;
        if (useFingertip) p = origin + dir * handLengthM;
        if (p.z > 0.05f)
        {
            cursorB = new Vector2((p.x / p.z) / tanH,
                                  (p.y / p.z) / tanV);
            validB = true;
        }

        // Press edge: capture now, hold until the release edge. The first
        // pinched frame still computes (so the latch is the position the user
        // aimed at), every later pinched frame replays it.
        if (freezeWhilePinched && receiver.Pinched)
        {
            latchA = cursorA;
            latchB = cursorB;
            latched = true;
        }
        else
        {
            latched = false;
        }
    }

    static float MapX(float n) => (n * 0.5f + 0.5f) * Screen.width;
    static float MapY(float n) => (0.5f - n * 0.5f) * Screen.height;

    void DrawCursor(Vector2 n, Color c, string label, bool pinch)
    {
        float x = MapX(n.x), y = MapY(n.y);
        bool off = Mathf.Abs(n.x) > 1f || Mathf.Abs(n.y) > 1f;
        Color col = pinch ? pinchTint : c;
        col.a = off ? 0.25f : 1f;

        Color prev = GUI.color;
        GUI.color = col;
        GUI.DrawTexture(new Rect(x - cursorSize * 0.5f, y - cursorSize * 0.5f,
                                 cursorSize, cursorSize),
                        Texture2D.whiteTexture);
        GUI.color = Color.black;
        GUI.Label(new Rect(x + cursorSize * 0.6f, y - 9f, 80f, 20f), label);
        GUI.color = prev;
    }

    void OnGUI()
    {
        if (receiver == null) return;

        // The virtual screen: where normalised [-1,1] lands.
        Color prev = GUI.color;
        GUI.color = new Color(1f, 1f, 1f, 0.12f);
        GUI.DrawTexture(new Rect(0, 0, Screen.width, 2), Texture2D.whiteTexture);
        GUI.DrawTexture(new Rect(0, Screen.height - 2, Screen.width, 2),
                        Texture2D.whiteTexture);
        GUI.DrawTexture(new Rect(0, 0, 2, Screen.height), Texture2D.whiteTexture);
        GUI.DrawTexture(new Rect(Screen.width - 2, 0, 2, Screen.height),
                        Texture2D.whiteTexture);
        GUI.color = prev;

        bool pinch = receiver.Pinched;
        if (validA) DrawCursor(cursorA, colorA, "A", pinch);
        if (validB) DrawCursor(cursorB, colorB, "B", pinch);

        GUI.color = receiver.Tracked ? colorA
                  : new Color(1f, 0.35f, 0.2f, 1f);
        GUI.Label(new Rect(12, 100, 700, 100),
            $"CURSOR EXPERIMENT  tracked {receiver.Tracked}\n" +
            $"A ray->plane  {cursorA.x,6:F3} {cursorA.y,6:F3}  " +
            $"{(validA ? "" : "invalid")}\n" +
            $"B hand pos    {cursorB.x,6:F3} {cursorB.y,6:F3}  " +
            $"{(validB ? "" : "invalid")}   " +
            $"point {(useFingertip ? "fingertip" : "wrist")}  " +
            $"fov {horizontalFovDeg:F0}  plane {planeDistance:F2} m");
    }
}
