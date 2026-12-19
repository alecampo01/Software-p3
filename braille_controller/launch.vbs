Dim WshShell
Set WshShell = CreateObject("WScript.Shell")

' Run the bat launcher (which starts Flask minimized and opens the browser)
WshShell.Run "cmd /c launch_server.bat", 0, False

' Open the dashboard in the default browser
WScript.Sleep 3000
WshShell.Run "http://127.0.0.1:5000"
