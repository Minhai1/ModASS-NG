LoadPlugin("__MODASS_PLUGIN__")

video = LWLibavVideoSource("__INPUT_VIDEO__")
return video.ModASS("__SUBTITLE_ASS__", backend="auto", matrix="bt709")
