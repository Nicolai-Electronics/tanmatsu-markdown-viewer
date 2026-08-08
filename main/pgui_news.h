#pragma once

// News screen. Currently just the shared header/footer chrome (same as
// home.c's menu_home() and pgui_home.c's menu_pgui_home()) with no content
// of its own yet; returns to its caller on any key press, unlike those two.
void menu_news(void);
