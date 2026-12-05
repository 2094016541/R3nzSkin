"""Ordered English -> Chinese replacement table for R3nzSkin/GUI.cpp.

LEFT  : exact literal as it appears in git HEAD (English, upstream).
RIGHT : Chinese string recovered by extracting GBK literals from
        artifacts/_probe/obj_full/GUI.obj, which was compiled from the
        localized source before it was damaged.

Verified pairing: both sides enumerate the same UI in the same order
(5 tabs, same combos, same buttons), so each zh string maps 1:1 onto the
English string at the same position in the UI.
"""

# (english_literal_inside_quotes, chinese_replacement_inside_quotes)
PAIRS = [
    # --- footer ---
    ("Last Build: ", "构建时间: "),

    # --- tab names (order matches: Local Player, Other Champs, Global Skins, Logger, Extras) ---
    ("Local Player", "本人"),
    ("Other Champs", "其他英雄"),
    ("Global Skins", "全局皮肤"),
    ("Logger", "日志"),
    ("Extras", "其它设置"),

    # --- tab 1: local player ---
    ("Player Skins Settings:", "本人皮肤设置:"),
    ("Current Skin", "当前皮肤"),
    ("Current Gear", "当前形态"),
    ("Current Ward Skin", "当前饰品皮肤"),

    # --- tab 2: other champions ---
    ("Other Champs Skins Settings:", "其他英雄皮肤设置:"),
    (" Enemy champions", " 敌方英雄"),
    (" Ally champions", " 友方英雄"),

    # --- tab 3: global ---
    ("Global Skins Settings:", "全局皮肤设置:"),
    ("Minion Skins:", "小兵皮肤"),
    ("Order Turret Skins:", "蓝色方防御塔皮肤"),
    ("Chaos Turret Skins:", "红色方防御塔皮肤"),
    ("Jungle Mobs Skins Settings:", "野怪皮肤设置:"),
    ("Current %s skin", "%s 皮肤"),

    # --- tab 4: logger (no strings of its own) ---

    # --- tab 5: extras ---
    ("Menu Key", "菜单按键"),
    ("HeroName based", "按英雄名显示"),
    ("PlayerName based", "按玩家名显示"),
    ("Rainbow Text", "彩虹文字"),
    ("Quick Skin Change", "快捷换肤"),
    ("It allows you to change skin without opening the menu with the key you assign from the keyboard.",
     "勾选后，无需打开菜单，用下面设置的按键即可切换皮肤。"),
    ("Previous Skin Key", "上一个皮肤按键"),
    ("Next Skin Key", "下一个皮肤按键"),
    ("No skins except local player", "除本人外全部恢复默认"),
    ("Sets the skins of all champions except the local player to the default skin.",
     "把所有英雄（本人除外）的皮肤恢复为默认。"),
    ("Random Skins", "随机皮肤"),
    ("Randomly changes the skin of all champions.", "随机更换所有英雄的皮肤。"),
    ("Font Scale", "字体缩放"),
    ("Changes the menu font scale.", "调整菜单字体大小。"),
    ("Force Close", "强制关闭"),
    ("You will be returned to the reconnect screen.", "关闭后会返回重连界面。"),
    ("FPS: %.0f FPS", "帧率: %.0f FPS"),

    # --- combo placeholder used by three dropdowns ---
    ("Default", "默认"),
]
