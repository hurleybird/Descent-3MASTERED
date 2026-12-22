SET (RENDERER_SOURCES
		renderer/Scene.h
		renderer/SceneCache.h
		renderer/DisplayImage.h
		renderer/gl_readback.h
		renderer/Scene.cpp
		renderer/SceneView.h
		renderer/SceneMeshExposure.h
		renderer/SceneRasterTrail.h
		renderer/SceneView.cpp
		renderer/SceneLighting.cpp
		renderer/SceneGeometry.cpp
		renderer/ScenePortals.cpp
		renderer/SceneImages.cpp
		renderer/SceneTerrain.cpp
		renderer/SceneFog.cpp
		renderer/gl_scene.cpp
		renderer/gl_scene_shadows.cpp
		renderer/RenderThread.cpp
		renderer/RenderThread.h
		renderer/gl_scene_lamp_cache.cpp
		renderer/gl_scene_lamp_bounce.cpp
		renderer/gl_scene_mover_shadows.cpp
		renderer/gl_scene_cockpit.cpp
		renderer/HardwareInternal.h
		renderer/RendererConfig.h
		renderer/globalvars.cpp
		renderer/gl_draw.cpp
		renderer/gl_framebuffer.cpp
		renderer/gl_ao.cpp
		renderer/gl_image.cpp
		renderer/gl_init.cpp
		renderer/gl_local.h
		renderer/gl_main.cpp
		renderer/gl_shader.cpp
		renderer/gl_shadersource.cpp
		
		renderer/gl_shared.h
		
		#renderer switchboard
		renderer/renderer.cpp
		renderer/IRenderer.h
		
		#GLAD gl loader
		renderer/gl.c
		renderer/wgl.c
		
		#3D system
		renderer/clipper.cpp
		renderer/draw.cpp
		renderer/instance.cpp
		renderer/points.cpp
		renderer/setup.cpp
		renderer/transforms.cpp)

set (RENDERER_SOURCES ${RENDERER_SOURCES} PARENT_SCOPE)
