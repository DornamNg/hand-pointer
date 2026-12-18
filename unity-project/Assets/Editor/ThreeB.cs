// 3b: the in-Unity self test, runnable without a human at the keyboard.
//
// Setup  builds the smallest scene that can answer "does the consumer agree
//        with the sender": one GameObject carrying PointerReceiver and
//        PointerTargetTest, receiver.convertToHeadFrame left at its default
//        (false) because this object IS the left camera. No colliders, no
//        packages -- the target plane geometry lives in the object's own
//        frame. A camera and a light are added only so a human can watch the
//        Game view; in batchmode they are inert.
//
// Play   opens that scene and enters play mode. That is all it does: the
//        numbers come from PointerTargetTest's own per-shot log line, and the
//        run is stopped from outside by tools/unity_3b.py once enough shots
//        have landed.
//
// Why the stopping is not done here: in -batchmode nothing ticks
// EditorApplication.update once play mode starts (measured: 168 shots arrived
// over 134 s while the 45 s timer never fired and this file's own
// "entered play mode" line was never printed). A timer inside the editor is
// therefore fiction in this configuration, and a harness that pretends to
// stop itself is worse than one that says it will not.
//
// Nothing in Assets/Scripts is modified for the sake of the harness: those are
// the files that ship.
//
// Run (the driver does both steps and parses the result):
//   python3 tools/unity_3b.py

#if UNITY_EDITOR
using System;
using System.Reflection;
using UnityEditor;
using UnityEditor.SceneManagement;
using UnityEngine;

public static class ThreeB
{
    const string ScenePath = "Assets/Scenes/ThreeB.unity";

    public static void Setup()
    {
        if (!AssetDatabase.IsValidFolder("Assets/Scenes"))
            AssetDatabase.CreateFolder("Assets", "Scenes");

        var scene = EditorSceneManager.NewScene(NewSceneSetup.EmptyScene, NewSceneMode.Single);

        var go = new GameObject("LeftEye");
        var receiver = go.AddComponent<PointerReceiver>();
        receiver.convertToHeadFrame = false;   // this object is the left camera
        receiver.originAtFingertip = false;    // wrist origin: udp_synth sends 0,0,0

        var test = go.AddComponent<PointerTargetTest>();
        test.planeDistance = 1.2f;
        test.gridSize = 5;
        test.gridSpacing = 0.12f;
        test.logEveryShot = true;

        // The batch test only reads log lines, so it needs neither of these.
        // A human watching the Game view needs both: without the cursor there
        // is no "tracked / pos" readout at all, and without a camera the view
        // says "No cameras rendering".
        //
        // The 3D ray drawer is left out on purpose: this scene is the 2D
        // cursor (mapping B) now, and a green ray across the screen only
        // competes with the cursor. Add PointerDebugDraw by hand when testing
        // the VR ray.
        go.AddComponent<HandCursor2D>();
        // 21-point skeleton overlay, projected through HandCursor2D's mapping.
        go.AddComponent<HandSkeletonDraw>();

        var camGo = new GameObject("MainCamera");
        camGo.tag = "MainCamera";
        var cam = camGo.AddComponent<Camera>();
        cam.transform.SetPositionAndRotation(Vector3.zero, Quaternion.identity);
        cam.clearFlags = CameraClearFlags.SolidColor;
        cam.backgroundColor = new Color(0.07f, 0.08f, 0.10f);
        cam.fieldOfView = 65f;
        cam.nearClipPlane = 0.02f;
        cam.farClipPlane = 50f;

        var lightGo = new GameObject("KeyLight");
        var light = lightGo.AddComponent<Light>();
        light.type = LightType.Directional;
        light.intensity = 1.15f;
        lightGo.transform.rotation = Quaternion.Euler(35f, -25f, 0f);

        EditorSceneManager.MarkSceneDirty(scene);
        bool saved = EditorSceneManager.SaveScene(scene, ScenePath);
        AssetDatabase.Refresh();
        Debug.Log($"[3b] setup: scene saved={saved} path={ScenePath}");
        EditorApplication.Exit(saved ? 0 : 1);
    }

    public static void Play()
    {
        EditorSceneManager.OpenScene(ScenePath);
        EditorApplication.isPlaying = true;
        Debug.Log("[3b] play: requested play mode; the driver stops this run");
    }

    /// Reads the counters PointerTargetTest keeps private. Callable from the
    /// driver while play mode is still up, so a report can be taken without
    /// trusting the log -- but the log is what the driver actually parses,
    /// because it is the same line a human would read in the console.
    public static void Dump()
    {
        var test = UnityEngine.Object.FindObjectOfType<PointerTargetTest>();
        var receiver = UnityEngine.Object.FindObjectOfType<PointerReceiver>();
        if (test == null || receiver == null)
        {
            Debug.Log("[3b] DUMP missing components");
            return;
        }
        int shots = Int(test, "shots");
        double sum = Dbl(test, "errorSum");
        double max = Dbl(test, "errorMax");
        Debug.Log($"[3b] DUMP shots={shots} mean={(shots > 0 ? sum / shots : 0.0):F3}cm " +
                  $"max={max:F3}cm dropped={receiver.DroppedPackets} tracked={receiver.Tracked}");
    }

    static FieldInfo Field(string name) =>
        typeof(PointerTargetTest).GetField(name, BindingFlags.Instance | BindingFlags.NonPublic);

    static int Int(object o, string name) => Convert.ToInt32(Field(name).GetValue(o));
    static double Dbl(object o, string name) => Convert.ToDouble(Field(name).GetValue(o));
}
#endif
