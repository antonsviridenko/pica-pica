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
package im.picapica.client;

import android.content.Intent;

import org.qtproject.qt5.android.bindings.QtActivity;

// The Qt 5 variant of ../../../../../src/im/picapica/client/PicaActivity.java,
// which it replaces in a Qt 5 build: the same, but for where Qt 5 has its
// activity.
public class PicaActivity extends QtActivity
{
    @Override
    protected void onNewIntent(Intent intent)
    {
        setIntent(intent);
        super.onNewIntent(intent);
    }
}
