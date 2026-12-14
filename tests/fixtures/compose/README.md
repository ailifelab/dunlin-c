Public, nonsecret macOS Compose broker fixture. Copy the entire fixture (including
.env) into a task-owned workspace before execution. The fixed local base image
redis:8.10.3 must already be installed; never install/pull on behalf of this test.
The test owns only its derived project, service, image and newly created bind
directory. The top-level name must be ignored. No published ports or user data.
