#include "app/local_number_normalizer.h"
#include <QTextStream>
#include <vector>
int main(){using forevertas::language::NormalizeSpoken;
 const std::vector<std::pair<QString,QString>> cases{
 {"Go to zero.","go to 0 seconds"},{"take me to the beginning of the replay","go to 0 seconds"},
 {"go to twelve fifty","go to 12.5 seconds"},{"threshold twelve fifty","threshold twelve fifty"},
 {"Could you go back half a second please?","go back 0.5 seconds"},{"jump back a second and a half","jump back 1.5 seconds"},
 {"go to three quarters of a second","go to 0.75 seconds"},{"threshold one point two five","threshold 1.25"},
 {"go from one point two to zero point zero five","go from 1.2 to 0.05"},{"use the second pass","use the 2nd pass"},
 {"wait one second","wait 1 second"},{"minus five","-5"},{"plus two kph","+2 kph"},
 {"one thousand two hundred and forty-five attempts","1245 attempts"},
 {"one hundred and two thousand three","102003"},{"go to tick one two","go to tick one two"},
 {"set speed to 0.5x","set speed to 0.5x"},{"rename this tab to one more","rename this tab to one more"},
 {"don't set speed to zero","don't set speed to 0"},{"two seconds and stop","2 seconds and stop"},
 {"zero point two five seconds","0.25 seconds"},{"go to twenty","go to 20"},{"pass first aid","pass first aid"},
 {"fifty thousand attempts","50000 attempts"},{"go to point five","go to 0.5"}};
 int f=0;for(auto &[a,b]:cases){auto s=NormalizeSpoken(a);if(s!=b){QTextStream(stderr)<<a<<" -> "<<s<<" != "<<b<<"\n";++f;}}QTextStream(stdout)<<cases.size()<<" number/time checks; "<<f<<" failures\n";return f?1:0;}
