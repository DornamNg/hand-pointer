// Draws what the receiver believes, so a wrong frame is visible in one second
// instead of after an afternoon of "the pointer feels off".
//
// Attach next to PointerReceiver on the same GameObject.
//
// Everything here goes through TryGetWorldRay, not TryGetRay: the latter is
// camera-local, and drawing it as-is puts the ray at the scene origin pointing
// along the camera's axes -- see the note in PointerReceiver.
//
// The ray is a LineRenderer, not Debug.DrawRay. Debug.DrawRay is a Gizmo: it
// reaches the Game view only when the Gizmos toggle in the toolbar is on, so a
// person checking "does the ray follow my hand" sees a black screen and
// concludes the link is broken. A real renderer is visible unconditionally.
//
// The OnGUI readout is kept because a number ("dir 0.768") answers questions a
// line cannot: which way, how much, and whether it is stuck.

using UnityEngine;
using UnityEngine.Rendering;

[RequireComponent(typeof(PointerReceiver))]
public class PointerDebugDraw : MonoBehaviour
{
    public float rayLength = 3f;
    public float lineWidth = 0.016f;
    public float tipSize = 0.04f;
    public Color trackedColor = new Color(0.2f, 1f, 0.6f, 1f);
    public Color lostColor = new Color(1f, 0.35f, 0.2f, 1f);
    public Color pinchColor = new Color(1f, 0.9f, 0.2f, 1f);

    PointerReceiver receiver;
    LineRenderer line;
    GameObject tip;

    void Awake()
    {
        receiver = GetComponent<PointerReceiver>();

        line = gameObject.AddComponent<LineRenderer>();
        line.positionCount = 2;
        line.useWorldSpace = true;
        line.startWidth = lineWidth;
        line.endWidth = lineWidth * 0.4f;
        line.numCapVertices = 4;
        line.shadowCastingMode = ShadowCastingMode.Off;
        line.receiveShadows = false;
        line.material = new Material(Shader.Find("Sprites/Default"));
        line.enabled = false;

        tip = GameObject.CreatePrimitive(PrimitiveType.Sphere);
        tip.name = "PointerTip";
        tip.transform.localScale = Vector3.one * tipSize;
        var box = tip.GetComponent<Collider>();
        if (box != null) Destroy(box);
        var tipRenderer = tip.GetComponent<Renderer>();
        tipRenderer.shadowCastingMode = ShadowCastingMode.Off;
        tipRenderer.receiveShadows = false;
        tipRenderer.material = new Material(Shader.Find("Sprites/Default"));
        tip.SetActive(false);
    }

    void Update()
    {
        if (!receiver.TryGetWorldRay(out Vector3 origin, out Vector3 direction))
        {
            line.enabled = false;
            tip.SetActive(false);
            return;
        }

        Color color = receiver.Pinched ? pinchColor
                    : receiver.Tracked ? trackedColor : lostColor;

        line.enabled = true;
        line.startColor = color;
        line.endColor = color;
        line.SetPosition(0, origin);
        line.SetPosition(1, origin + direction * rayLength);

        tip.SetActive(true);
        tip.transform.position = origin + direction * rayLength;
        tip.GetComponent<Renderer>().material.color = color;
    }

    void OnGUI()
    {
        if (receiver == null) return;
        GUI.color = receiver.Pinched ? pinchColor
                  : receiver.Tracked ? trackedColor : lostColor;
        GUI.Label(new Rect(12, 12, 620, 80),
            $"tracked {receiver.Tracked}  pinched {receiver.Pinched}  " +
            $"dropped {receiver.DroppedPackets}\n" +
            $"local  origin {receiver.AimOrigin:F3}  dir {receiver.AimDirection:F3}\n" +
            $"frame  {(receiver.convertToHeadFrame ? "head" : "left eye")}  " +
            $"ray  {(receiver.Tracked ? "green" : "red")}");
    }
}
