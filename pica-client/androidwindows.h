/*
	(c) Copyright  2012 - 2026 Anton Sviridenko
	https://picapica.im

	This program is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, version 3.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program.  If not, see <https://www.gnu.org/licenses/>.
*/
#ifndef ANDROIDWINDOWS_H
#define ANDROIDWINDOWS_H

// Android only: makes windows laid out for a desktop fit a phone screen, and
// keeps the one on top the active one. Called once, right after the
// QApplication is created.
void adaptWindowsToAndroid();

#endif // ANDROIDWINDOWS_H
