# JNI callbacks are looked up by name from native code
-keep class com.firemirror.personal.airplay.NativeReceiver { *; }
-keep interface com.firemirror.personal.airplay.NativeReceiver$Listener { *; }
-keep class * implements com.firemirror.personal.airplay.NativeReceiver$Listener { *; }
