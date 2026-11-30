// libFuzzer harnesses for OpenRAVE's in-memory loaders (libopenrave-core).
//
// One source, one binary per FUZZ_MODE:
//   FUZZ_LOAD_JSON      EnvironmentBase::LoadData, JSON scene   (jsonparser/jsonreader.cpp)
//   FUZZ_LOAD_MSGPACK   EnvironmentBase::LoadData, msgpack scene (openravemsgpack.cpp + jsonreader.cpp)
//   FUZZ_LOAD_COLLADA   EnvironmentBase::LoadData, COLLADA scene (colladaparser/colladareader.cpp)
//   FUZZ_LOAD_XML       EnvironmentBase::LoadData, OpenRAVE XML <Environment> (xmlreaders-core.cpp)
//   FUZZ_READ_KINBODY   EnvironmentBase::ReadKinBodyData (XML / JSON / COLLADA / DirectX .x)
//   FUZZ_READ_ROBOT     EnvironmentBase::ReadRobotData   (XML / JSON / COLLADA / DirectX .x)
//   FUZZ_TRAJECTORY     TrajectoryBase::deserialize (XML and binary trajectory formats)
//   FUZZ_STREAM_READERS operator>> for ConfigurationSpecification / IkParameterization / TriMesh /
//                       PlannerParameters (first byte selects the type), then operator<< back
//
// State kept across inputs on purpose: the OpenRAVE runtime (RaveInitialize), whose plugin
// database and reader registry no input can change, and the log level, fixed at startup.
// The environment is NOT kept: every input gets a fresh one (RaveCreateEnvironment, no simulation
// thread), destroyed afterwards. env->Reset() alone would leave environment-level settings an input
// can set (unit, gravity, keywords, description, revision, uInt64Parameters) for the next input.
//
// An OpenRAVE XML <environment> can name a plugin (<plugin>NAME</plugin> -> RaveLoadPlugin), which
// dlopen()s "libNAME.so" from the system library path: any library on the box would be loaded,
// run its constructors and stay mapped for every later input. dlopen is mocked below (a libc call,
// not project code): after LLVMFuzzerInitialize it fails, which RaveLoadPlugin handles like a
// missing plugin, so the XML reader's plugin path still runs but no input changes the process.
#include <openrave-core.h>
#include <openrave/openrave.h>

#include <dlfcn.h>

#include <cstdint>
#include <exception>
#include <sstream>
#include <string>

using namespace OpenRAVE;

static EnvironmentBasePtr g_env;
static bool g_dlopenBlocked = false;

// Overrides libc's dlopen for libopenrave's DynamicLibrary (plugindatabase.cpp); forwards until
// initialization is done, then fails the way dlopen does for a library that is not there.
extern "C" void* dlopen(const char* filename, int flags)
{
    using dlopen_fn = void* (*)(const char*, int);
    static dlopen_fn real = reinterpret_cast<dlopen_fn>(dlsym(RTLD_NEXT, "dlopen"));
    if (g_dlopenBlocked || real == nullptr) {
        return nullptr;
    }
    return real(filename, flags);
}

extern "C" int LLVMFuzzerInitialize(int*, char***)
{
    RaveInitialize(false, Level_Fatal);  // loads whatever plugins exist (none are built)
    g_dlopenBlocked = true;
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    std::string input(reinterpret_cast<const char*>(data), size);

    // Format preconditions come from EnvironmentBase::LoadData's own dispatch contract
    // (environment-core.h: _IsColladaData / _IsJSONData / _IsMsgPackData): an input that the
    // dispatcher would route to another target's parser is rejected, not rewritten.
    const bool isCollada = input.find("<COLLADA") != std::string::npos;
    const bool isJSON = input.size() >= 2 && input[0] == '{';
    const bool isMsgPack = input.size() > 0 && !std::isprint(static_cast<unsigned char>(input[0]));
#if defined(FUZZ_LOAD_JSON)
    if (isCollada || !isJSON) return -1;
#elif defined(FUZZ_LOAD_MSGPACK)
    if (isCollada || isJSON || !isMsgPack) return -1;
#elif defined(FUZZ_LOAD_COLLADA)
    if (!isCollada) return -1;
#elif defined(FUZZ_LOAD_XML)
    if (isCollada || isJSON || isMsgPack) return -1;
#elif defined(FUZZ_STREAM_READERS)
    if (input.empty()) return -1;  // the first byte selects the reader
#endif
    (void)isCollada; (void)isJSON; (void)isMsgPack;

    g_env = RaveCreateEnvironment(0);  // 0: no simulation thread
    try {
#if defined(FUZZ_LOAD_JSON) || defined(FUZZ_LOAD_MSGPACK) || defined(FUZZ_LOAD_COLLADA) || defined(FUZZ_LOAD_XML)
        g_env->LoadData(input);
#elif defined(FUZZ_READ_KINBODY)
        KinBodyPtr body = g_env->ReadKinBodyData(KinBodyPtr(), input);
        if (!!body) {
            body->GetLinks().size();
            body->ComputeAABB();
        }
#elif defined(FUZZ_READ_ROBOT)
        RobotBasePtr robot = g_env->ReadRobotData(RobotBasePtr(), input);
        if (!!robot) {
            robot->GetManipulators().size();
            robot->ComputeAABB();
        }
#elif defined(FUZZ_TRAJECTORY)
        TrajectoryBasePtr traj = RaveCreateTrajectory(g_env, "");
        std::istringstream ss(input);
        traj->deserialize(ss);
        dReal duration = traj->GetDuration();
        size_t numpoints = traj->GetNumWaypoints();
        if (numpoints > 0 && duration >= 0 && duration < 1e6) {
            std::vector<dReal> sample;
            traj->Sample(sample, 0);
            traj->Sample(sample, duration * 0.5);
            traj->Sample(sample, duration);
        }
        std::ostringstream out;
        traj->serialize(out);
#elif defined(FUZZ_STREAM_READERS)
        const unsigned char sel = static_cast<unsigned char>(input[0]) % 4;
        std::istringstream ss(input.substr(1));
        std::ostringstream out;
        switch (sel) {
        case 0: { ConfigurationSpecification spec; ss >> spec; out << spec; spec.IsValid(); break; }
        case 1: { IkParameterization ik; ss >> ik; out << ik; break; }
        case 2: { TriMesh mesh; ss >> mesh; out << mesh; mesh.ComputeAABB(); break; }
        default: { PlannerParameters params; ss >> params; out << params; break; }
        }
#else
#error "define one FUZZ_* mode"
#endif
    }
    catch (const std::exception&) {
        // openrave_exception and parser errors: the input was rejected
    }
    g_env->Destroy();
    g_env.reset();
    return 0;
}
