// Known-answer functional tests for libopenrave-core's loaders, built with the project's normal
// flags (no sanitizers). Prints one "PASS <name>" / "FAIL <name>: <why>" line per test; mayhem/test.sh
// counts them. Optional argv[1]: a directory to write JSON/msgpack conversions of the inputs into
// (used once to generate fuzz seeds).
#include <openrave-core.h>
#include <openrave/openrave.h>

#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

using namespace OpenRAVE;

static int g_pass = 0, g_fail = 0;

static void check(const std::string& name, bool ok, const std::string& why)
{
    if (ok) { std::cout << "PASS " << name << std::endl; ++g_pass; }
    else { std::cout << "FAIL " << name << ": " << why << std::endl; ++g_fail; }
}

static std::string readFile(const std::string& path)
{
    std::ifstream f(path.c_str(), std::ios::binary);
    std::stringstream ss; ss << f.rdbuf();
    return ss.str();
}

static bool near(dReal a, dReal b) { return std::fabs(a - b) < 1e-6; }

int main(int argc, char** argv)
{
    const std::string src = getenv("SRC") ? getenv("SRC") : "/mayhem";
    RaveInitialize(false, Level_Fatal);
    EnvironmentBasePtr env = RaveCreateEnvironment(0);

    // 1. OpenRAVE XML kinbody: box0 has one link with one box geometry of known extents.
    {
        KinBodyPtr body;
        try { body = env->ReadKinBodyData(KinBodyPtr(), readFile(src + "/src/data/box0.kinbody.xml")); } catch (const std::exception& e) {}
        bool ok = !!body && body->GetName() == "box0" && body->GetLinks().size() == 1
                  && body->GetLinks()[0]->GetGeometries().size() == 1;
        Vector ext;
        if (ok) {
            KinBody::GeometryConstPtr g = body->GetLinks()[0]->GetGeometries()[0];
            ext = g->GetBoxExtents();
            ok = g->GetType() == GT_Box && near(ext.x, 0.1) && near(ext.y, 0.05) && near(ext.z, 0.1);
        }
        check("xml_kinbody_box0", ok, "unexpected name/links/geometry");
    }

    // 2. OpenRAVE XML robot with joints: barrettwam is a 7-DOF arm + 4-DOF hand with one manipulator.
    {
        RobotBasePtr robot;
        try { robot = env->ReadRobotURI(src + "/src/robots/barrettwam.robot.xml"); } catch (const std::exception& e) {}
        bool ok = !!robot && robot->GetDOF() == 11 && robot->GetManipulators().size() == 1;
        check("xml_robot_barrettwam_dof", ok, robot ? ("dof=" + std::to_string(robot->GetDOF()) + " manips=" + std::to_string(robot->GetManipulators().size())) : "not loaded");
    }

    // 3. XML environment -> JSON -> LoadData round trip keeps the bodies and their geometry.
    for (const char* fmt : {"json", "msgpack"}) {
        EnvironmentBasePtr e1 = RaveCreateEnvironment(0);
        bool loaded = false;
        try { loaded = e1->Load(src + "/src/data/box0.kinbody.xml"); } catch (const std::exception& e) {}
        std::string out = std::string(argc > 1 ? argv[1] : "/tmp") + "/selftest_box0." + fmt;
        bool ok = loaded;
        if (ok) {
            try { e1->Save(out, EnvironmentBase::SO_Everything); } catch (const std::exception& e) { ok = false; }
        }
        EnvironmentBasePtr e2 = RaveCreateEnvironment(0);
        if (ok) {
            try { ok = e2->LoadData(readFile(out)); } catch (const std::exception& e) { ok = false; }
        }
        std::vector<KinBodyPtr> bodies;
        if (ok) { e2->GetBodies(bodies); ok = bodies.size() == 1 && bodies[0]->GetName() == "box0"; }
        if (ok) {
            Vector ext = bodies[0]->GetLinks()[0]->GetGeometries()[0]->GetBoxExtents();
            ok = near(ext.x, 0.1) && near(ext.y, 0.05) && near(ext.z, 0.1);
        }
        check(std::string("roundtrip_") + fmt, ok, "bodies/extents differ after save+load");
        e1->Destroy(); e2->Destroy();
    }

    // 4. COLLADA: box0.dae holds one kinbody.
    {
        EnvironmentBasePtr e1 = RaveCreateEnvironment(0);
        bool ok = false;
        try { ok = e1->LoadData(readFile(src + "/test/testdata/box0.dae")); } catch (const std::exception& e) {}
        std::vector<KinBodyPtr> bodies;
        e1->GetBodies(bodies);
        check("collada_box0", ok && bodies.size() == 1 && bodies[0]->GetLinks().size() >= 1,
              "bodies=" + std::to_string(bodies.size()));
        e1->Destroy();
    }

    // 5. Trajectory serialize/deserialize preserves waypoints and timing.
    {
        TrajectoryBasePtr t = RaveCreateTrajectory(env, "");
        ConfigurationSpecification spec;
        spec.AddGroup("joint_values tester 0", 1, "linear");
        spec.AddDeltaTimeGroup();
        t->Init(spec);
        std::vector<dReal> pts = {0.0, 0.0, 1.0, 1.0, 3.0, 2.0};  // (value, deltatime) x3
        t->Insert(0, pts);
        std::stringstream ss;
        t->serialize(ss);
        TrajectoryBasePtr t2 = RaveCreateTrajectory(env, "");
        bool ok = true;
        try { t2->deserialize(ss); } catch (const std::exception& e) { ok = false; }
        std::vector<dReal> s;
        if (ok) {
            ok = t2->GetNumWaypoints() == 3 && near(t2->GetDuration(), 3.0);
            t2->Sample(s, 2.0);
            ConfigurationSpecification::Group g = t2->GetConfigurationSpecification().GetGroupFromName("joint_values");
            ok = ok && near(s.at(g.offset), 2.0);  // linear between 1.0@t=1 and 3.0@t=3
        }
        check("trajectory_roundtrip_sample", ok, "waypoints/duration/sample mismatch");
    }

    env->Destroy();
    RaveDestroy();
    std::cout << "SUMMARY passed=" << g_pass << " failed=" << g_fail << std::endl;
    return g_fail == 0 ? 0 : 1;
}
