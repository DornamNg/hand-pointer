package org.hvrg.handpointer;

import android.content.SharedPreferences;

/**
 * Gesture -> system action mapping. Gesture codes match HandGesture in
 * core/include/hand_pointer/gesture_classifier.h (the 7 preset names + None).
 * Pinch (thumb + index) is fixed to click/drag; Open_Palm drives the cursor
 * and is intentionally not assignable.
 */
final class GestureMapping {
    static final int G_NONE = 0;
    static final int G_CLOSED_FIST = 1;
    static final int G_OPEN_PALM = 2;
    static final int G_POINTING_UP = 3;
    static final int G_THUMB_DOWN = 4;
    static final int G_THUMB_UP = 5;
    static final int G_VICTORY = 6;
    static final int G_ILOVEYOU = 7;

    static final int ACT_NONE = 0;
    static final int ACT_BACK = 1;
    static final int ACT_HOME = 2;
    static final int ACT_RECENTS = 3;
    static final int ACT_NOTIFICATIONS = 4;
    static final int ACT_QUICK_SETTINGS = 5;
    static final int ACT_LOCK_SCREEN = 6;
    static final int ACT_SCREENSHOT = 7;
    static final int ACT_VOLUME_UP = 8;
    static final int ACT_VOLUME_DOWN = 9;
    static final int ACT_MEDIA_PLAY_PAUSE = 10;
    static final int ACT_MEDIA_NEXT = 11;
    static final int ACT_MEDIA_PREV = 12;
    static final int ACT_SWIPE_UP = 13;
    static final int ACT_SWIPE_DOWN = 14;
    static final int ACT_SWIPE_LEFT = 15;
    static final int ACT_SWIPE_RIGHT = 16;
    static final int ACT_POWER_DIALOG = 17;

    static final int[] ACTION_IDS = {
            ACT_NONE, ACT_BACK, ACT_HOME, ACT_RECENTS, ACT_NOTIFICATIONS,
            ACT_QUICK_SETTINGS, ACT_LOCK_SCREEN, ACT_SCREENSHOT,
            ACT_VOLUME_UP, ACT_VOLUME_DOWN, ACT_MEDIA_PLAY_PAUSE,
            ACT_MEDIA_NEXT, ACT_MEDIA_PREV, ACT_SWIPE_UP, ACT_SWIPE_DOWN,
            ACT_SWIPE_LEFT, ACT_SWIPE_RIGHT, ACT_POWER_DIALOG
    };

    static final String[] ACTION_LABELS = {
            "无（不触发）", "返回 Back", "Home 回桌面", "最近任务", "通知栏",
            "快捷设置", "锁屏", "截屏", "音量 +", "音量 -", "媒体 播放/暂停",
            "媒体 下一曲", "媒体 上一曲", "上滑", "下滑", "左滑", "右滑", "电源菜单"
    };

    /** Gestures the user can map (Open_Palm is the cursor pose and excluded). */
    static final int[] ASSIGNABLE_GESTURES = {
            G_CLOSED_FIST, G_VICTORY, G_POINTING_UP, G_THUMB_UP, G_THUMB_DOWN, G_ILOVEYOU
    };
    static final String[] ASSIGNABLE_LABELS = {
            "握拳 Closed_Fist", "剪刀手 Victory", "食指上指 Pointing_Up",
            "拇指向上 Thumb_Up", "拇指向下 Thumb_Down", "六 ILoveYou"
    };
    static final String[] ASSIGNABLE_TIPS = {
            "默认 Home；保持约 0.5 秒", "默认 返回；保持约 0.5 秒", "可自定义；保持约 0.5 秒",
            "可自定义；保持约 0.5 秒", "可自定义；保持约 0.5 秒", "可自定义；保持约 0.5 秒"
    };

    static String key(int gesture) {
        return "gesture_action_" + gesture;
    }

    static int defaultAction(int gesture) {
        if (gesture == G_VICTORY) return ACT_BACK;
        if (gesture == G_CLOSED_FIST) return ACT_HOME;
        return ACT_NONE;
    }

    static int actionFor(SharedPreferences prefs, int gesture) {
        if (gesture <= G_NONE || gesture == G_OPEN_PALM || gesture > G_ILOVEYOU) {
            return ACT_NONE;
        }
        return prefs.getInt(key(gesture), defaultAction(gesture));
    }

    static void resetDefaults(SharedPreferences prefs) {
        SharedPreferences.Editor ed = prefs.edit();
        for (int g = 1; g <= G_ILOVEYOU; g++) {
            ed.putInt(key(g), defaultAction(g));
        }
        ed.apply();
    }

    static String actionLabel(int action) {
        for (int i = 0; i < ACTION_IDS.length; i++) {
            if (ACTION_IDS[i] == action) return ACTION_LABELS[i];
        }
        return "未知动作(" + action + ")";
    }

    static int actionIndexOf(int action) {
        for (int i = 0; i < ACTION_IDS.length; i++) {
            if (ACTION_IDS[i] == action) return i;
        }
        return 0;
    }

    static String gestureLogName(int gesture) {
        switch (gesture) {
            case G_CLOSED_FIST: return "Closed_Fist";
            case G_VICTORY: return "Victory";
            case G_POINTING_UP: return "Pointing_Up";
            case G_THUMB_UP: return "Thumb_Up";
            case G_THUMB_DOWN: return "Thumb_Down";
            case G_ILOVEYOU: return "ILoveYou";
            case G_OPEN_PALM: return "Open_Palm";
            default: return "None";
        }
    }

    private GestureMapping() {
    }
}
