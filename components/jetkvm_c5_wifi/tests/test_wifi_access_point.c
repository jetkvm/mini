#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "wifi_access_point.h"

static void test_password_has_three_groups_of_readable_characters(void)
{
    /* Bytes 0 to 28 select each character of the alphabet once; 29 wraps to
     * the first one. */
    const uint8_t low[WIFI_ACCESS_POINT_PASSWORD_RANDOM] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    const uint8_t high[WIFI_ACCESS_POINT_PASSWORD_RANDOM] = {17, 18, 19, 20, 21, 22,
                                                             23, 24, 25, 26, 27, 28};
    const uint8_t wrap[WIFI_ACCESS_POINT_PASSWORD_RANDOM] = {29, 58, 255, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    char password[WIFI_ACCESS_POINT_PASSWORD_CAPACITY];
    wifi_access_point_password(low, password);
    assert(strcmp(password, "abcd-efgh-jknp") == 0);
    wifi_access_point_password(high, password);
    assert(strcmp(password, "vxyz-2345-6789") == 0);
    wifi_access_point_password(wrap, password);
    /* 255 = 8 * 29 + 23. */
    assert(strcmp(password, "aa4a-aaaa-aaaa") == 0);
}

static void test_password_check_takes_only_made_passwords(void)
{
    assert(wifi_access_point_password_valid("abcd-efgh-jknp"));
    assert(wifi_access_point_password_valid("vxyz-2345-6789"));
    assert(!wifi_access_point_password_valid(NULL));
    assert(!wifi_access_point_password_valid(""));
    assert(!wifi_access_point_password_valid("abcd-efgh-jkn"));
    assert(!wifi_access_point_password_valid("abcd-efgh-jknpq"));
    assert(!wifi_access_point_password_valid("abcdxefgh-jknp"));
    assert(!wifi_access_point_password_valid("abcd-efgh-jk-p"));
    /* The characters left out of the alphabet. A password of firmware that
     * had m and w is made again. */
    assert(!wifi_access_point_password_valid("abcd-efgh-jknl"));
    assert(!wifi_access_point_password_valid("abcd-efgh-jkn0"));
    assert(!wifi_access_point_password_valid("abcd-efgh-jknm"));
    assert(!wifi_access_point_password_valid("abcd-efgh-jknw"));
    assert(!wifi_access_point_password_valid("Abcd-efgh-jknp"));
}

static void test_channel_avoids_the_neighbors(void)
{
    assert(wifi_access_point_channel(NULL, 0) == 1);
    const wifi_access_point_neighbor_t on_1[] = {{1, -50}};
    assert(wifi_access_point_channel(on_1, 1) == 6);
    const wifi_access_point_neighbor_t on_1_and_6[] = {{1, -80}, {6, -80}};
    assert(wifi_access_point_channel(on_1_and_6, 2) == 11);
    /* One strong neighbor is more traffic than two weak ones. */
    const wifi_access_point_neighbor_t strong_on_11[] = {{1, -85}, {1, -85}, {6, -80},
                                                         {6, -78}, {11, -40}};
    assert(wifi_access_point_channel(strong_on_11, 5) == 1);
}

static void test_channel_counts_overlap_and_only_2g(void)
{
    /* Channel 3 overlaps 1 and 6; channel 9 overlaps 6 and 11. Only 6 gets
     * both. */
    const wifi_access_point_neighbor_t between[] = {{3, -50}, {9, -50}, {1, -90}};
    assert(wifi_access_point_channel(between, 3) == 11);
    /* 5 GHz neighbors and a record without a channel do not count. */
    const wifi_access_point_neighbor_t other_band[] = {{36, -30}, {149, -30}, {0, -30}, {11, -90},
                                                       {6, -90}};
    assert(wifi_access_point_channel(other_band, 5) == 1);
    /* Channel 14 is 3 channels from 11. */
    const wifi_access_point_neighbor_t japan[] = {{14, -50}, {1, -70}, {6, -70}, {6, -70}};
    assert(wifi_access_point_channel(japan, 4) == 1);
}

int main(void)
{
    test_password_has_three_groups_of_readable_characters();
    test_password_check_takes_only_made_passwords();
    test_channel_avoids_the_neighbors();
    test_channel_counts_overlap_and_only_2g();
    puts("wifi_access_point tests passed");
    return 0;
}
