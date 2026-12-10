// The copy inside the other library: an older one, in the same namespace, in
// the same object as the function that library's users call.
namespace YAML {
int answer() {
    return 6;
}
}  // namespace YAML

namespace copy = YAML;

int esmf_answer() {
    return copy::answer();
}
