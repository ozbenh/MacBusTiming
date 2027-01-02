/* IWMEdge: the alert that asks before writing. Cancel is item 1, the default. */

#include "Dialogs.r"

resource 'ALRT' (128) {
	{60, 40, 200, 472},
	128,
	{
		OK, visible, sound1,
		OK, visible, sound1,
		OK, visible, sound1,
		OK, visible, sound1
	},
	noAutoCenter
};

resource 'DITL' (128) {
	{
		{108, 342, 128, 422}, Button { enabled, "Cancel" },
		{108, 250, 128, 330}, Button { enabled, "Write" },
		{10, 70, 98, 422}, StaticText { disabled,
			"The disk just put in ^0 will be damaged: IWMEdge writes test "
			"tracks over tracks 2 to 7 and 40 to 45 of its first side. Use a scratch "
			"disk, and erase it before using it again. Write it?" }
	}
};
