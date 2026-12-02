#include "../Propagation.h"
#include <assert.h>
#include <stdio.h>

static const char *sample =
"<?xml version=\"1.0\" encoding=\"ISO-8859-1\"?>\n<solar>\n<solardata>\n"
"<source url=\"http://www.hamqsl.com/solar.html\">N0NBH</source>\n"
"<updated> 07 Nov 2026 0745 GMT</updated>\n<solarflux>145</solarflux>\n<aindex> 8</aindex>\n"
"<kindex> 2</kindex>\n<kindexnt>No Report</kindexnt>\n<xray>B5.6</xray>\n<sunspots>120</sunspots>\n"
"<heliumline>143.2</heliumline><solarwind>412.5</solarwind><signalnoise>S1-S2</signalnoise><muf>NoRpt</muf>\n<geomagfield>QUIET</geomagfield>\n"
"<calculatedconditions>\n"
"<band name=\"80m-40m\" time=\"day\">Fair</band>\n<band name=\"30m-20m\" time=\"day\">Good</band>\n"
"<band name=\"17m-15m\" time=\"day\">Good</band>\n<band name=\"12m-10m\" time=\"day\">Fair</band>\n"
"<band name=\"80m-40m\" time=\"night\">Good</band>\n<band name=\"30m-20m\" time=\"night\">Good</band>\n"
"<band name=\"17m-15m\" time=\"night\">Fair</band>\n<band name=\"12m-10m\" time=\"night\">Poor</band>\n"
"</calculatedconditions>\n<calculatedvhfconditions>\n"
"<phenomenon name=\"vhf-aurora\" location=\"northern_hemi\">Band Closed</phenomenon>\n"
"</calculatedvhfconditions>\n</solardata>\n</solar>\n";

int main()
{
  PropData d;
  assert(propParse(sample, &d));
  assert(d.valid && d.sfi == 145 && d.ssn == 120 && d.aIndex == 8 && d.kIndex == 2);
  assert(!strcmp(d.xray, "B5.6"));
  assert(!strcmp(d.updated, "07 Nov 2026 0745 GMT"));
  assert(!strcmp(d.geomag, "QUIET"));
  assert(d.day[0] == PROP_FAIR && d.day[1] == PROP_GOOD && d.day[3] == PROP_FAIR);
  assert(d.night[0] == PROP_GOOD && d.night[2] == PROP_FAIR && d.night[3] == PROP_POOR);
  assert(!propParse("<html>error</html>", &d) && !d.valid);
  assert(propParse(sample, &d) && !strcmp(d.noise, "S1-S2") && d.wind == 412 && d.muf[0] == 0);

  // NOAA Kp forecast, current format (array of objects)
  static const char *kpObj =
    "[{\"time_tag\":\"2026-11-30T09:00:00\",\"kp\":2.33,\"observed\":\"observed\",\"noaa_scale\":null},"
    "{\"time_tag\":\"2026-11-30T21:00:00\",\"kp\":3.0,\"observed\":\"estimated\",\"noaa_scale\":null},"
    "{\"time_tag\":\"2026-12-01T00:00:00\",\"kp\":1.67,\"observed\":\"predicted\",\"noaa_scale\":null},"
    "{\"time_tag\":\"2026-12-01T03:00:00\",\"kp\":5.33,\"observed\":\"predicted\",\"noaa_scale\":\"G1\"},"
    "{\"time_tag\":\"2026-12-02T00:00:00\",\"kp\":4,\"observed\":\"predicted\",\"noaa_scale\":null},"
    "{\"time_tag\":\"2026-12-03T00:00:00\",\"kp\":2,\"observed\":\"predicted\",\"noaa_scale\":null},"
    "{\"time_tag\":\"2026-12-04T00:00:00\",\"kp\":7,\"observed\":\"predicted\",\"noaa_scale\":null}]";
  KpForecast k;
  assert(kpParse(kpObj, &k));
  assert(k.count == 6 && k.kp10[0] == 30 && k.kp10[1] == 17 && k.kp10[2] == 53);
  assert(!strcmp(k.firstDay, "2026-11-30") && k.firstHour == 21);
  assert(!strcmp(k.dayDate[0], "2026-11-30") && !strcmp(k.dayDate[1], "2026-12-01") && !strcmp(k.dayDate[2], "2026-12-02"));
  assert(k.dayMax10[0] == 30 && k.dayMax10[1] == 53 && k.dayMax10[2] == 40);

  // Older format (array of arrays with a header row)
  static const char *kpArr =
    "[[\"time_tag\",\"kp\",\"observed\",\"noaa_scale\"],"
    "[\"2026-12-01 00:00:00\",\"1.67\",\"observed\",null],"
    "[\"2026-12-01 03:00:00\",\"2.33\",\"predicted\",null]]";
  assert(kpParse(kpArr, &k) && k.count == 1 && k.kp10[0] == 23 && k.firstHour == 3);
  assert(!kpParse("<html>busy</html>", &k));

  printf("TestPropagation: all tests passed\n");
  return 0;
}
