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

import org.qtproject.qt.android.bindings.QtActivity;

// Qt's activity, keeping the intent it was last brought to the front with.
//
// The activity is singleTop, so a tapped notification reaches the running
// one through onNewIntent(), and getIntent() goes on returning the intent it
// was first started with unless told otherwise. PicaSysTray looks at
// getIntent() when the app becomes active, to tell a tap on the new message
// notification from any other way back into the app.
public class PicaActivity extends QtActivity
{
    @Override
    protected void onNewIntent(Intent intent)
    {
        setIntent(intent);
        super.onNewIntent(intent);
    }
}
