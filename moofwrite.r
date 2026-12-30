/* MOOFWrite: the alert that asks before writing. Cancel is item 1, the default. */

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
			"The disk \"^0\" in the internal drive will be erased: MOOFWrite writes "
			"the tracks of \"^1\" over all of it. Everything on \"^0\" will be lost. "
			"Write it?" }
	}
};
