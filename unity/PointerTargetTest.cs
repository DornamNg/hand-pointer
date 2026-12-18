// Answers "指哪打哪" with a number instead of an opinion.
//
// Attach next to PointerReceiver. It draws a grid of dots on a plane in front
// of the eye and, on every press, reports how far the ray landed from the dot
// you were pointing at. No colliders, no scene setup: the intersection is
// computed in the pointer's own frame, so this works in an empty scene.
//
// Reading the number:
//   < 3 cm at 1.2 m   the pipeline agrees with your hand; ship it
//   3-8 cm            usable, but the aim vector or the yaw sign is off
//   > 8 cm, or the
//   error changes sign
//   between left and
//   right of the grid a sign flip (x mirrored) or the 22.6 deg yaw applied
//                     twice / not at all -- check `convertToHeadFrame`
//
// Errors that grow with distance are a scale problem (calibration), errors that
// stay flat are an offset problem (frame), and a constant angular error is what
// a wrong yaw looks like.

using UnityEngine;

[RequireComponent(typeof(PointerReceiver))]
public class PointerTargetTest : MonoBehaviour
{
    [Header("Target plane (in this object's local frame)")]
    public float planeDistance = 1.2f;
    public int gridSize = 5;
    public float gridSpacing = 0.12f;
    public float dotRadius = 0.01f;

    [Header("Report")]
    public bool logEveryShot = true;

    PointerReceiver receiver;

    // Pressed fires on the receive thread while OnGUI reads, so the counters
    // are behind the same kind of lock the receiver uses. The values are only
    // ever written in one place, but a float read mid-write is still a torn
    // read and this costs nothing.
    readonly object gate = new object();

    int shots;
    float errorSum;
    float errorMax;
    float lastErrorCm = -1f;
    Vector2 lastHit;
    // The 5x5 grid is symmetric, so "distance to the nearest node" cannot see
    // an axis error at all: a mirrored ray lands exactly on another dot and
    // still scores 0.0 cm. The index is what makes the mistake visible -- if
    // you aimed at the top-left dot and this says top-right, x is mirrored.
    int lastNodeX = -1;
    int lastNodeY = -1;

    void Awake()
    {
        receiver = GetComponent<PointerReceiver>();
        receiver.Pressed += OnPressed;
    }

    void OnDestroy()
    {
        if (receiver != null) receiver.Pressed -= OnPressed;
    }

    /// Intersect the local-frame ray with the target plane. Returns false when
    /// the ray points away from the plane or the tracker has no answer.
    bool TryHitPlane(out Vector2 hit)
    {
        hit = Vector2.zero;
        if (!receiver.TryGetRay(out Vector3 origin, out Vector3 dir)) return false;
        if (Mathf.Abs(dir.z) < 1e-3f) return false;
        float t = (planeDistance - origin.z) / dir.z;
        if (t <= 0f) return false;
        Vector3 p = origin + dir * t;
        hit = new Vector2(p.x, p.y);
        return true;
    }

    /// Nearest grid node, in the same local plane coordinates.
    Vector2 NearestNode(Vector2 p, out int ix, out int iy)
    {
        float half = (gridSize - 1) * 0.5f * gridSpacing;
        ix = Mathf.RoundToInt((p.x + half) / gridSpacing);
        iy = Mathf.RoundToInt((p.y + half) / gridSpacing);
        ix = Mathf.Clamp(ix, 0, gridSize - 1);
        iy = Mathf.Clamp(iy, 0, gridSize - 1);
        return new Vector2(ix * gridSpacing - half, iy * gridSpacing - half);
    }

    void OnPressed()
    {
        // Pressed fires on the receive thread, but the numbers are only read
        // here, so the snapshot is enough -- no scene graph is touched.
        if (!TryHitPlane(out Vector2 hit)) return;
        Vector2 node = NearestNode(hit, out int nodeX, out int nodeY);
        float errorCm = Vector2.Distance(hit, node) * 100f;
        int shotIndex;
        lock (gate)
        {
            lastHit = hit;
            lastErrorCm = errorCm;
            lastNodeX = nodeX;
            lastNodeY = nodeY;
            shots++;
            shotIndex = shots;
            errorSum += errorCm;
            errorMax = Mathf.Max(errorMax, errorCm);
        }
        if (logEveryShot)
        {
            Debug.Log($"[pointer] shot {shotIndex}: node ({nodeX},{nodeY})  " +
                      $"error {errorCm:F1} cm at {planeDistance:F2} m  " +
                      $"(hit {hit.x:F3},{hit.y:F3})");
        }
    }

    void OnGUI()
    {
        GUI.color = Color.white;
        int snapshotShots, snapshotNodeX, snapshotNodeY;
        float snapshotMean, snapshotMax, snapshotLast;
        lock (gate)
        {
            snapshotShots = shots;
            snapshotMean = shots > 0 ? errorSum / shots : 0f;
            snapshotMax = errorMax;
            snapshotLast = lastErrorCm;
            snapshotNodeX = lastNodeX;
            snapshotNodeY = lastNodeY;
        }
        string stats = snapshotShots > 0
            ? $"shots {snapshotShots}   mean {snapshotMean:F1} cm   max {snapshotMax:F1} cm"
            : "point at a dot, then pinch";
        GUI.Label(new Rect(12, 96, 620, 60),
            $"target plane {planeDistance:F2} m, {gridSize}x{gridSize} dots\n{stats}" +
            (snapshotLast >= 0f
                ? $"   last {snapshotLast:F1} cm at node ({snapshotNodeX},{snapshotNodeY})"
                : ""));
    }

    void OnDrawGizmos()
    {
        // The grid lives in local space, so a wrong transform shows up as a
        // grid that is not where you think it is -- which is the point.
        float half = (gridSize - 1) * 0.5f * gridSpacing;
        Gizmos.color = new Color(1f, 1f, 1f, 0.35f);
        for (int iy = 0; iy < gridSize; iy++)
        {
            for (int ix = 0; ix < gridSize; ix++)
            {
                Vector3 local = new Vector3(ix * gridSpacing - half,
                                            iy * gridSpacing - half,
                                            planeDistance);
                Gizmos.DrawWireSphere(transform.TransformPoint(local), dotRadius);
            }
        }

        if (lastErrorCm < 0f) return;
        Gizmos.color = lastErrorCm < 3f ? Color.green : Color.yellow;
        Vector3 here = new Vector3(lastHit.x, lastHit.y, planeDistance);
        Gizmos.DrawSphere(transform.TransformPoint(here), dotRadius * 1.6f);

        // The node it was scored against, drawn as a ring. With a mirrored x
        // this ring sits on the dot across the centre while you aimed at the
        // one on this side -- the error number stays 0.0 and the ring is the
        // only thing that tells you.
        if (lastNodeX >= 0)
        {
            float nodeHalf = (gridSize - 1) * 0.5f * gridSpacing;
            Vector3 nodePos = new Vector3(lastNodeX * gridSpacing - nodeHalf,
                                          lastNodeY * gridSpacing - nodeHalf,
                                          planeDistance);
            Gizmos.color = Color.white;
            Gizmos.DrawWireSphere(transform.TransformPoint(nodePos), dotRadius * 2.2f);
        }
    }
}
