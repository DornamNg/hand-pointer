// Draws the 21 hand landmarks as a skeleton over the 2D cursor view.
//
// The probe appends the 21 triangulated landmarks to the HVPP1 packet (after
// the existing fields, so an older receiver just ignores them). They are in
// the left-camera frame, the same frame as the ray, so they are projected
// through HandCursor2D's own head-frame + FOV mapping -- the skeleton and the
// cursor therefore agree on where the hand is.
//
// A white outline of the hand (the other option) would need a silhouette or a
// segmentation mask; the landmarks are already computed and cost 63 floats per
// packet, so the skeleton is the cheap way to see the hand.

using UnityEngine;

[RequireComponent(typeof(PointerReceiver), typeof(HandCursor2D))]
public class HandSkeletonDraw : MonoBehaviour
{
    [Header("Drawing")]
    public bool showSkeleton = true;
    public Color boneColor = new Color(1f, 1f, 1f, 0.9f);
    public Color jointColor = new Color(1f, 1f, 1f, 1f);
    public float boneWidth = 2f;
    public float jointSize = 5f;
    public bool showLabel = true;

    // MediaPipe's hand landmark connections, 0-based.
    static readonly int[] Bones = new int[]
    {
        0, 1, 1, 2, 2, 3, 3, 4,          // thumb
        0, 5, 5, 6, 6, 7, 7, 8,          // index
        5, 9, 9, 10, 10, 11, 11, 12,     // middle
        9, 13, 13, 14, 14, 15, 15, 16,   // ring
        13, 17, 17, 18, 18, 19, 19, 20,  // pinky
        0, 17                            // palm base
    };

    PointerReceiver receiver;
    HandCursor2D cursor;
    readonly Vector3[] points = new Vector3[PointerReceiver.LandmarkCount];
    readonly Vector2[] screen = new Vector2[PointerReceiver.LandmarkCount];
    readonly bool[] visible = new bool[PointerReceiver.LandmarkCount];
    int visibleCount;

    void Awake()
    {
        receiver = GetComponent<PointerReceiver>();
        cursor = GetComponent<HandCursor2D>();
    }

    void Update()
    {
        visibleCount = 0;
        if (!showSkeleton || !receiver.CopyLandmarks(points))
        {
            for (int i = 0; i < visible.Length; ++i) visible[i] = false;
            return;
        }
        for (int i = 0; i < points.Length; ++i)
        {
            // (0,0,0) is the sender's "not measured" sentinel.
            visible[i] = false;
            if (points[i].sqrMagnitude <= 1e-8f) continue;
            if (!cursor.ProjectNormalised(points[i], out Vector2 n)) continue;
            if (n.x <= -1.5f || n.x >= 1.5f || n.y <= -1.5f || n.y >= 1.5f)
                continue;
            screen[i] = new Vector2(MapX(n.x), MapY(n.y));
            visible[i] = true;
            ++visibleCount;
        }
    }

    static float MapX(float n) => (n * 0.5f + 0.5f) * Screen.width;
    static float MapY(float n) => (0.5f - n * 0.5f) * Screen.height;

    void DrawLine(Vector2 a, Vector2 b, Color color, float width)
    {
        Vector2 d = b - a;
        float len = d.magnitude;
        if (len < 0.5f) return;
        float angle = Mathf.Atan2(d.y, d.x) * Mathf.Rad2Deg;
        Matrix4x4 prev = GUI.matrix;
        GUIUtility.RotateAroundPivot(angle, a);
        GUI.color = color;
        GUI.DrawTexture(new Rect(a.x, a.y - width * 0.5f, len, width),
                        Texture2D.whiteTexture);
        GUI.matrix = prev;
    }

    void OnGUI()
    {
        if (!showSkeleton || receiver == null || cursor == null) return;

        Color prev = GUI.color;
        for (int i = 0; i + 1 < Bones.Length; i += 2)
        {
            int a = Bones[i], b = Bones[i + 1];
            if (visible[a] && visible[b])
                DrawLine(screen[a], screen[b], boneColor, boneWidth);
        }
        for (int i = 0; i < points.Length; ++i)
        {
            if (!visible[i]) continue;
            GUI.color = jointColor;
            GUI.DrawTexture(new Rect(screen[i].x - jointSize * 0.5f,
                                     screen[i].y - jointSize * 0.5f,
                                     jointSize, jointSize),
                            Texture2D.whiteTexture);
        }
        if (showLabel)
        {
            GUI.color = jointColor;
            GUI.Label(new Rect(12, 186, 400, 22),
                $"skeleton {visibleCount}/{points.Length}");
        }
        GUI.color = prev;
    }
}
